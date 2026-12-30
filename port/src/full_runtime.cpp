#include "full_runtime.hpp"
#include "../../include/spotify_radio.h"
#include "../../src/controller.h"
#include "config.hpp"
#include "ad_break.hpp"
#include "input_router.hpp"
#include "parked_volume.hpp"
#include "spotify_dialogue.hpp"
#include "spotify_route.hpp"
#include "vehicle_music.hpp"
#include "stations.hpp"
#include "cover_art.hpp"
#include "game_audio.hpp"
#include "lyrics.hpp"
#include "level.hpp"
#include "native_menu.hpp"
#include "native_sources.hpp"
#include "platform/http.hpp"
#include "platform/music_watch.hpp"
#include "youtube.hpp"
#include "plex.hpp"
#include "subsonic.hpp"
#include "server_music.hpp"
#include "spotify.hpp"
#include "spotify_capture.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <dlfcn.h>
#include <dbus/dbus.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace fm {
Config g_cfg;
RadioEngine g_engine;
namespace native {
namespace {
std::mutex logger_mutex;
std::deque<std::string> logger_messages;
std::atomic_bool logger_has_messages{false};
void log_line(const char* fmt, ...)
{
    if (!g_logging_enabled.load(std::memory_order_relaxed)) return;
    va_list args;
    va_start(args, fmt);
    char text[4096]{};
    std::vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    std::lock_guard lock(logger_mutex);
    if (logger_messages.size() < 1024) {
        logger_messages.emplace_back(text);
        logger_has_messages.store(true, std::memory_order_release);
    }
}
void flush_logs(const NativeBlock& native)
{
    if (!logger_has_messages.load(std::memory_order_acquire)) return;
    std::deque<std::string> messages;
    {
        std::lock_guard lock(logger_mutex);
        messages.swap(logger_messages);
        logger_has_messages.store(false, std::memory_order_release);
    }
    if (!native.log || !g_logging_enabled.load(std::memory_order_relaxed)) return;
    for (const auto& message : messages) native.log(native.context, message.c_str(), message.size());
}
bool genre_name_is(const std::string& value, const char* lower_literal)
{
    const size_t n = std::strlen(lower_literal);
    if (value.size() != n) return false;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        if (static_cast<char>(std::tolower(c)) != lower_literal[i]) return false;
    }
    return true;
}
std::uint32_t station_genre_mode(const std::string& genre)
{
    if (genre.empty() || genre_name_is(genre, "none") || genre_name_is(genre, "off") ||
        genre_name_is(genre, "0")) return 1;
    if (genre_name_is(genre, "any")) return 2;
    return 0;
}

std::uint32_t joaat_string(const std::string& text)
{
    std::uint32_t hash = 0;
    for (char ch : text) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
        hash += static_cast<std::uint8_t>(ch);
        hash += hash << 10;
        hash ^= hash >> 6;
    }
    hash += hash << 3;
    hash ^= hash >> 11;
    hash += hash << 15;
    return hash;
}

std::string opaque_id(const char* prefix, const std::string& value)
{
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char ch : value) { hash ^= ch; hash *= 1099511628211ull; }
    return prefix + std::to_string(hash);
}
// An internet radio stream line from streams.txt: "Name=https://..." (Name is optional).
std::string stream_url(const std::string& text)
{
    size_t at = text.find("http://");
    const size_t secure = text.find("https://");
    if (at == std::string::npos || (secure != std::string::npos && secure < at)) at = secure;
    if (at == std::string::npos) return {};
    std::string url = text.substr(at);
    while (!url.empty() && (url.back() == ' ' || url.back() == '\t' || url.back() == '\r')) url.pop_back();
    if (url.size() > 2048) return {};
    for (const char ch : url) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte <= 32 || ch == '"' || ch == '\'' || ch == '<' || ch == '>' || ch == '\\') return {};
    }
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos || scheme + 3 >= url.size()) return {};
    return url;
}

std::vector<fm::Station> load_streams(const std::filesystem::path& path)
{
    std::vector<fm::Station> out;
    std::string text;
    if (!menu::read_file(path, text)) {
        log_line("custom-radio: could not read streams.txt");
        return out;
    }
    std::unordered_set<std::string> seen;
    unsigned line_number = 0;
    for_each_config_line(text, [&](const std::string& raw) {
        ++line_number;
        const std::string line = trim_config(line_number == 1 && raw.rfind("\xef\xbb\xbf", 0) == 0 ? raw.substr(3) : raw);
        if (line.empty() || line[0] == '#' || line[0] == ';') return;
        const std::string url = stream_url(line);
        if (url.empty()) {
            log_line("custom-radio: invalid stream URL on streams.txt line %u", line_number);
            return;
        }
        if (!seen.insert(url).second) return;
        const size_t h = line.find("http");
        std::string name = h != std::string::npos ? trim_config(line.substr(0, h)) : std::string();
        if (!name.empty() && name.back() == '=') name = trim_config(name.substr(0, name.size() - 1));
        if (name.empty()) name = "Live Radio " + std::to_string(out.size() + 1);
        fm::Station station;
        station.name = platform::widen(name);
        station.url = url;
        station.live_ffmpeg = true;
        out.push_back(std::move(station));
    });
    return out;
}

std::string normalized_server(std::string value)
{
    while (!value.empty() && value.back() == '/') value.pop_back();
    if (value.find("://") == std::string::npos) value = "http://" + value;
    return value;
}
template <size_t N>
void copy_text(char (&out)[N], std::string_view value)
{
    std::memset(out, 0, N);
    if (value.empty()) return;
    const size_t length = std::min(value.size(), N - 1);
    size_t valid = length;
    if (length < value.size()) {
        while (valid > 0 && (static_cast<unsigned char>(value[valid]) & 0xc0) == 0x80) --valid;
    }
    std::memcpy(out, value.data(), valid);
}
std::string lower_name(std::string value)
{
    for (char& ch : value) ch = static_cast<char>(std::tolower(static_cast<std::uint8_t>(ch)));
    return value;
}
std::uint32_t png_crc(std::uint32_t crc, const std::uint8_t* data, std::size_t size)
{
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int bit = 0; bit < 8; ++bit)
                c = c & 1u ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    for (std::size_t i = 0; i < size; ++i)
        crc = table[(crc ^ data[i]) & 0xffu] ^ (crc >> 8);
    return crc;
}
void append_be32(std::vector<std::uint8_t>& out, std::uint32_t value)
{
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}
void png_chunk(std::vector<std::uint8_t>& out, const char type[4],
               const std::uint8_t* data, std::size_t size)
{
    append_be32(out, static_cast<std::uint32_t>(size));
    const auto* type_bytes = reinterpret_cast<const std::uint8_t*>(type);
    out.insert(out.end(), type_bytes, type_bytes + 4);
    if (size) out.insert(out.end(), data, data + size);
    std::uint32_t crc = png_crc(0xffffffffu, type_bytes, 4);
    if (size) crc = png_crc(crc, data, size);
    append_be32(out, crc ^ 0xffffffffu);
}
std::vector<std::uint8_t> encode_cover_png(const CoverImage& image)
{
    if (image.w <= 0 || image.h <= 0) return {};
    const std::size_t stride = static_cast<std::size_t>(image.w) * 4;
    if (image.rgba.size() != stride * static_cast<std::size_t>(image.h)) return {};
    std::vector<std::uint8_t> rows;
    rows.reserve((stride + 1) * static_cast<std::size_t>(image.h));
    for (int y = 0; y < image.h; ++y) {
        rows.push_back(0); // filter: None
        const auto* row = image.rgba.data() + stride * static_cast<std::size_t>(y);
        rows.insert(rows.end(), row, row + stride);
    }
    // A zlib stream with stored deflate blocks keeps this encoder self-contained:
    // the host's image loader only accepts encoded files (PNG/JPEG/...), not raw RGBA.
    std::vector<std::uint8_t> deflate;
    deflate.push_back(0x78);
    deflate.push_back(0x01);
    std::size_t offset = 0;
    do {
        const std::size_t count = std::min<std::size_t>(65535, rows.size() - offset);
        const bool final_block = offset + count == rows.size();
        deflate.push_back(final_block ? 1 : 0);
        deflate.push_back(static_cast<std::uint8_t>(count));
        deflate.push_back(static_cast<std::uint8_t>(count >> 8));
        const auto inverse = static_cast<std::uint16_t>(~static_cast<std::uint16_t>(count));
        deflate.push_back(static_cast<std::uint8_t>(inverse));
        deflate.push_back(static_cast<std::uint8_t>(inverse >> 8));
        deflate.insert(deflate.end(), rows.begin() + static_cast<std::ptrdiff_t>(offset),
                       rows.begin() + static_cast<std::ptrdiff_t>(offset + count));
        offset += count;
    } while (offset < rows.size());
    std::uint32_t a = 1, b = 0;
    for (std::uint8_t byte : rows) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    append_be32(deflate, (b << 16) | a);
    std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    std::uint8_t ihdr[13]{};
    const auto width = static_cast<std::uint32_t>(image.w);
    const auto height = static_cast<std::uint32_t>(image.h);
    ihdr[0] = width >> 24; ihdr[1] = width >> 16; ihdr[2] = width >> 8; ihdr[3] = width;
    ihdr[4] = height >> 24; ihdr[5] = height >> 16; ihdr[6] = height >> 8; ihdr[7] = height;
    ihdr[8] = 8; // bit depth
    ihdr[9] = 6; // RGBA
    png_chunk(png, "IHDR", ihdr, sizeof ihdr);
    png_chunk(png, "IDAT", deflate.data(), deflate.size());
    png_chunk(png, "IEND", nullptr, 0);
    return png;
}
} // namespace

struct Runtime {
    struct List {
        enum Kind { youtube, plex, subsonic } kind;
        int slot = -1;
        std::string name, id, key, url;
        std::vector<YtTrack> tracks;
    };
    std::filesystem::path data;
    std::filesystem::path links_root;
    NativeBlock block{};
    sr_output output{};
    platform::AudioOps audio{};
    bool stopping = false;
    bool engine_ready = false;
    bool game_feed_active = false;
    std::uint64_t native_track_duration = 0;
    std::uint64_t native_track_remaining = 0;
    std::uint64_t native_music_only = 0;
    std::uint64_t native_track_sound = 0;
    std::uint64_t native_skip_forward = 0;
    std::uint64_t native_door_angle = 0, native_door_has = 0, native_door_broken = 0;
    std::uint64_t native_entity_exists = 0, native_entity_coords = 0;
    uint64_t music_only_last = 0;
    uint64_t ad_last_ns = 0;
    bool ad_tuned = false;
    fm::AdBreak ad_break;
    uint64_t track_lengths_last = 0;
    uint64_t custom_left_last = 0;
    float last_custom_len = -1.0f;
    bool station_lengths_synced = false;
    std::array<float, 32> station_lengths{};
    bool music_only_logged = false;
    bool focused = false;
    std::atomic_bool paused{false};
    std::atomic_bool skip_pending{false};
    bool skip_current = false;
    unsigned last_title_seq = 0;
    unsigned beat_seq = 0;
    unsigned cached_np_seq = ~0u;
    NowPlaying cached_np{};
    std::string cached_np_key;
    std::string cached_np_youtube;
    enum class SlotKind : uint8_t {
        none = 0,
        local,
        spotify,
        apple,
        tidal,
        youtube,
        plex,
        subsonic,
        media_app,
        stream,
        folder,
    };
    int cached_source_station = -2;
    bool cached_source_visible = false;
    bool source_name_dirty = false;
    std::string cached_lyric;
    bool cached_lyric_synced = false;
    bool station_name_synced = false;
    std::string active_station;
    bool active_station_synced = false;
    bool custom_logo_synced = false;
    bool custom_logo_base_synced = false;
    uint64_t skip_request_ms = 0;
    bool custom_selected = false;
    bool heard_logged = false;
    bool last_powered = false;
    int last_preload = -1;
    uint64_t last_youtube_check = 0, last_save = 0, last_remember_pos = 0;
    uint64_t youtube_txt_mtime = 0;
    std::array<std::string, RadioEngine::kMaxStations> ids{};
    std::array<SlotKind, RadioEngine::kMaxStations> slot_kinds{};
    std::array<bool, RadioEngine::kMaxStations> slot_removed{};
    std::vector<std::string> known_youtube;
    std::unordered_set<int> manual_youtube_slots;
    struct StationMember {
        std::string name;
        std::string dir;
        int engine_index = -1;
        std::string logo_file;
        int volume = -1;
        int shuffle = -1;
    };
    struct ExtraStation {
        std::uint32_t hash = 0;
        int engine_index = -1;
        std::string name;
        int id = 0;
        std::string dir, folder, logo_file, source;
        bool is_group = false;
        bool on_wheel = true;
        int position = 0;
        int volume = -1;
        int shuffle = -1;
        std::string world_genre;
        int world_share = -1;
        int own_world_mode = -1;   // -1 inherit global policy; 0 genre, 1 none, 2 any
        std::uint64_t object = 0;  // cached controller clone object once registered
        std::vector<StationMember> members;
        int active_member = 0;
    };
    std::vector<ExtraStation> extra_stations;
    std::array<float, 90> extra_lengths{};
    bool separate_stations = false;
    bool show_custom_effective = true;
    bool extra_playback_dirty = true;
    uint32_t wheel_room = 7;
    std::string station_prev_id, station_cur_id;
    int current_wheel_station = 0, previous_wheel_station = 0;
    bool wheel_station_tracking = false;
    bool parked_ring_active = false;
    bool parked_ring_failed = false;
    int parked_member_engine = -1;
    void* controller = nullptr;
    std::uint32_t current_custom_hash = 0xF60CF1EAu;
    std::uint32_t music_only_hash = 0;
    std::uint32_t ad_hash = 0xF60CF1EAu;
    int ad_station = -1;
    int auto_car_source = -1;
    std::uint32_t auto_car_wheel = 0;
    std::array<int, 64> plex_slots{}, subsonic_slots{};
    std::string plex_scope, subsonic_scope, saved_id, saved_name, pending_id;
    std::string resume_source, resume_song;
    double resume_pos = 0.0;
    int saved_index = -1;
    bool last_custom = false;
    std::vector<fm::Station> startup_links;
    std::vector<std::string> startup_youtube_urls;
    std::vector<int> youtube_slots;
    PlexSetup startup_plex;
    SubsonicConfig startup_subsonic;
    std::vector<SubsonicSource> startup_subsonic_wanted;
    bool youtube_started = false;
    bool plex_started = false;
    bool subsonic_started = false;
    std::unordered_map<int, std::vector<YtTrack>> tracks;
    std::unordered_map<std::string, std::string> youtube_status;
    std::unordered_map<std::string, uint64_t> youtube_ticket;
    uint64_t next_ticket = 0;
    std::vector<List> pending;
    std::mutex pending_mutex, menu_mutex, info_mutex;
    fm::native::MenuSnapshot menu_snapshot;
    uint32_t menu_revision = 0;
    sr_info info{};
    PlaybackInfo playback{};
    std::shared_ptr<const CoverImage> cover;
    std::vector<std::uint8_t> cover_png;
    std::uint64_t cover_png_revision = 0;
    std::uint64_t cover_hash = 0;
    std::uint64_t artwork_rev_seq = 0;
    fm::native::MenuOptions menu_options;
    std::unique_ptr<fm::native::MenuHost> menu;
    fm::input::ControlRouter controls;
    struct VehicleState {
        bool valid = false, seated = false;
        std::uint32_t kind = 0;
        std::uint64_t lo = 0, hi = 0;
    };
    VehicleState vehicle;
    ExitGesture exit_gesture;
    fm::SpotifyParkingTimer parking_timer;
    bool y_tap_pending = false;
    std::uint16_t last_pad = 0;
    bool last_seated = false;
    bool custom_was_live = false;
    std::uint64_t last_car_lo = 0, last_car_hi = 0, parked_car_lo = 0, parked_car_hi = 0;
    uint64_t door_checked = 0;
    float door_factor = 1.0f;
    float parked_distance_gain = 1.0f;
    float parked_x = 0.0f, parked_y = 0.0f, parked_z = 0.0f;
    platform::MusicWatch music;
    CoverArt artwork;
    Lyrics lyrics;
    std::string station_name = "Custom";
    std::string custom_logo = "logo.png";
    std::string custom_logo_base = "logo.png";
    std::atomic_bool xbox_prompts{true};
    bool menu_open = false;
    float dialogue_gain = 1.0f;
    uint64_t dialogue_at = 0;
    fm::SpotifyDialogue spotify_duck;
    // #171: without logo.png the station's picture comes from the first song's cover.
    std::atomic<bool> logo_quit{false};
    std::atomic<bool> logo_busy{false};
    std::atomic<bool> logo_done{false};
    bool logo_youtube_tried = false;
    std::thread logo_worker;

    ~Runtime();
    void try_logo_from_local(const std::vector<std::wstring>& files);
    void try_logo_from_youtube(const std::string& video_id);
    void init(std::string config_error);
    explicit Runtime(const std::filesystem::path& folder, const sr_output& out,
                      const platform::AudioOps& sound, const NativeBlock& block);
    bool can_add() const
    {
        return g_engine.station_count() < std::min<size_t>(RadioEngine::kMaxStations, ids.size());
    }
    bool slot_wanted(int index) const
    {
        if (index < 0 || index >= static_cast<int>(slot_kinds.size()) || slot_removed[index]) return false;
        switch (slot_kinds[index]) {
            case SlotKind::local: return g_cfg.local_music;
            case SlotKind::spotify: return g_cfg.spotify && (!g_cfg.hide_uninstalled || streaming_app_installed(1));
            case SlotKind::apple: return g_cfg.apple_music;
            case SlotKind::tidal: return g_cfg.tidal && (!g_cfg.hide_uninstalled || streaming_app_installed(3));
            case SlotKind::media_app: return g_cfg.media_app;
            case SlotKind::stream: return true;
            case SlotKind::youtube: return g_cfg.youtube;
            case SlotKind::plex: return g_cfg.plex;
            case SlotKind::subsonic: return g_cfg.subsonic;
            case SlotKind::folder: return true;
            case SlotKind::none: return false;
        }
        return false;
    }
    int add_source(fm::Station station, std::string id, SlotKind kind)
    {
        const int index = g_engine.add_station(std::move(station));
        if (index >= 0 && index < static_cast<int>(ids.size())) {
            ids[index] = std::move(id);
            slot_kinds[index] = kind;
            slot_removed[index] = false;
            g_engine.set_station_off(index, !slot_wanted(index));
        }
        return index;
    }
    void start_youtube_if_needed();
    void start_plex_if_needed();
    void start_subsonic_if_needed();
    void remember(int index, bool request = false);
    void remember_position(bool now);
    void load_state();
    void save_state(const char* error = nullptr);
    void build_sources();
    void prepare_stations(std::vector<fm::Station>& stations);
    std::string prepare_station_logo(const std::filesystem::path& dir, const std::vector<std::wstring>& files,
                                     int id, const std::string& name);
    void apply_extra_station_settings();
    int extra_wheel_for_engine(int engine_index) const;
    int extra_target_engine(const ExtraStation& station) const;
    bool change_station_source(bool next);
    std::vector<menu::StationInfo> list_station_menu();
    std::vector<std::string> list_station_groups();
    std::string set_station_menu(const std::string& id, const std::string& key, const std::string& value);
    ExtraStation* extra_for_wheel(std::uint32_t wheel);
    const ExtraStation* extra_for_wheel(std::uint32_t wheel) const;
    std::uint32_t double_tap_target_hash() const;
    void filters_youtube(std::filesystem::path file);
    void queue_youtube(const fm::Station& station, bool retry = false);
    void reconcile_youtube();
    void check_youtube_txt();
    fm::native::Sources links_sources() const
    {
        return fm::native::Sources(data, data, {}, data, data);
    }
    void accept_lists();
    void publish(const sr_state&);
    void take_input(const input::Frame&, uint32_t flags);
    void apply(const menu::Field&);
    void resolve_game_audio_natives();
    void install_game_audio();
    void setup_ad_break();
    void cancel_ad_break();
    void set_vehicle(const RadioSource* source);
    void attach_controller(void* handle);
    void sync_extra_stations();
    std::uint32_t selected_custom_hash(std::uint32_t wheel_index) const;
    bool spotify_source_active() const;
    int spotify_slot() const;
    float cabin_door_factor();
    bool parked_car_in_range(float lx, float ly, float lz, float& gain);
    void set_music_only(bool on);
    std::uint32_t custom_track_sound();
    bool skip_radio_forward(float seconds);
    float native_track_seconds(std::uint64_t hash, std::uint32_t station) const;
    float native_track_left(std::uint32_t station) const;
    void sync_sources(bool bootstrap_providers = true);
    void manage_movie_sources();
    void construct_menu();
    void refresh_menu();
    std::string service_error;
};

const char kDefaultYoutube[] =
    "# GTA6 Custom Radio - YouTube / YouTube Music / SoundCloud links\n"
    "#\n"
    "# One link per line: a playlist, an album or a single video. YouTube Music links work too, and so do\n"
    "# SoundCloud links: a track, a set (playlist), or an artist's tracks or likes page.\n"
    "# Each link is a music source on the Custom station (switch with the source button shown in the\n"
    "# controls box while the radio wheel is open, or Page Down).\n"
    "# You can put a name before a link:\n"
    "#   Chill Mix=https://music.youtube.com/playlist?list=...\n"
    "# Lines starting with # are ignored. Changes count while the game runs: a link you put in is added\n"
    "# and a link you take out leaves Custom, a second or two after you save the file.\n"
    "\n";
const char kPlaceholderYoutube[] = "# Custom Radio sources: one URL per line. Alias=https://example.com/video\n";

std::uint64_t file_mtime(const std::filesystem::path& file)
{
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(file, ec);
    if (ec) return 0;
    const auto value = std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
    return value > 0 ? static_cast<std::uint64_t>(value) : 1;
}

void module_anchor() {}
std::filesystem::path module_folder()
{
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&module_anchor), &info) || !info.dli_fname) return {};
    std::error_code ec;
    const auto path = std::filesystem::weakly_canonical(std::filesystem::path(info.dli_fname), ec);
    return ec || !path.has_parent_path() ? std::filesystem::path{} : path.parent_path();
}

bool has_link_line(const std::string& text)
{
    size_t at = 0;
    while (at < text.size()) {
        const size_t end = text.find('\n', at);
        size_t begin = at;
        const size_t stop = end == std::string::npos ? text.size() : end;
        while (begin < stop && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r')) ++begin;
        if (begin < stop && text[begin] != '#' && text[begin] != ';' &&
            text.find("http", begin) < stop) return true;
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return false;
}

void create_if_missing(const std::filesystem::path& file, std::string_view text)
{
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) return;
    if (std::filesystem::path parent = file.parent_path(); !parent.empty())
        std::filesystem::create_directories(parent, ec);
    std::ofstream out(file, std::ios::app);
    if (out) out << text;
    else log_line("custom-radio: could not create %s", file.string().c_str());
}

// User data must live in the mod's persistent data directory: the launcher replaces
// the mod folder on update and deletes it on removal. Move anything a previous build
// left beside the .so back into the persistent directory.
void migrate_music_folder(const std::filesystem::path& data_dir, const std::filesystem::path& module_dir)
{
    if (module_dir.empty()) return;
    std::error_code ec;
    const auto target = data_dir / "music";
    const auto legacy = module_dir / "music";
    if (!std::filesystem::exists(legacy, ec)) return;
    if (!std::filesystem::exists(target, ec)) {
        std::filesystem::create_directories(data_dir, ec);
        std::filesystem::rename(legacy, target, ec);
        if (ec) {
            ec.clear();
            if (std::filesystem::is_symlink(legacy, ec)) {
                const auto link = std::filesystem::read_symlink(legacy, ec);
                if (!ec) std::filesystem::create_symlink(link, target, ec);
            } else if (std::filesystem::is_directory(legacy, ec)) {
                std::filesystem::copy(legacy, target,
                    std::filesystem::copy_options::recursive |
                    std::filesystem::copy_options::skip_existing, ec);
            }
            if (ec) log_line("custom-radio: could not move the local music folder: %s", ec.message().c_str());
        }
        if (std::filesystem::exists(target, ec)) {
            std::error_code remove_ec;
            std::filesystem::remove_all(legacy, remove_ec);
        }
        return;
    }
    if (std::filesystem::is_symlink(legacy, ec)) {
        ec.clear();
        std::filesystem::remove(legacy, ec);
        return;
    }
    if (!std::filesystem::is_directory(legacy, ec)) return;
    std::error_code walk_ec;
    bool skipped = false;
    for (std::filesystem::recursive_directory_iterator it(legacy, std::filesystem::directory_options::skip_permission_denied, walk_ec), end;
         !walk_ec && it != end; it.increment(walk_ec)) {
        const auto relative = std::filesystem::relative(it->path(), legacy, walk_ec);
        if (walk_ec) break;
        const auto destination = target / relative;
        if (it->is_directory(walk_ec)) {
            std::filesystem::create_directories(destination, walk_ec);
            continue;
        }
        if (!it->is_regular_file(walk_ec) || std::filesystem::exists(destination, walk_ec)) {
            skipped = true;
            continue;
        }
        std::filesystem::create_directories(destination.parent_path(), walk_ec);
        std::filesystem::rename(it->path(), destination, walk_ec);
        if (walk_ec) {
            walk_ec.clear();
            std::filesystem::copy_file(it->path(), destination, walk_ec);
        }
        if (walk_ec) { skipped = true; break; }
    }
    std::error_code cleanup;
    if (!walk_ec && !skipped) std::filesystem::remove_all(legacy, cleanup);
}

void migrate_youtube_file(const std::filesystem::path& target, const std::filesystem::path& legacy)
{
    if (legacy.empty() || legacy == target) return;
    std::string legacy_text;
    if (!menu::read_file(legacy, legacy_text)) return;
    std::string current;
    const bool have_current = menu::read_file(target, current);
    if (!have_current || !has_link_line(current)) {
        std::error_code ec;
        if (!target.parent_path().empty()) std::filesystem::create_directories(target.parent_path(), ec);
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << legacy_text;
        out.close();
        std::error_code remove_ec;
        std::filesystem::remove(legacy, remove_ec);
        return;
    }
    std::string combined = current;
    if (!combined.empty() && combined.back() != '\n') combined.push_back('\n');
    bool added = false;
    size_t at = 0;
    while (at < legacy_text.size()) {
        const size_t end = legacy_text.find('\n', at);
        std::string line = legacy_text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line.front() != '#' && line.front() != ';' &&
            line.find("http") != std::string::npos &&
            current.find(line) == std::string::npos && combined.find(line) == std::string::npos) {
            combined += line;
            combined.push_back('\n');
            added = true;
        }
        if (end == std::string::npos) break;
        at = end + 1;
    }
    if (added) {
        std::error_code ec;
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << combined;
        if (!out) return;
    }
    std::error_code remove_ec;
    std::filesystem::remove(legacy, remove_ec);
}
std::string open_folder(const std::filesystem::path& folder)
{
    std::string command = "/usr/bin/xdg-open";
    if (access(command.c_str(), X_OK) != 0) return "xdg-open is not available.";
    std::string utf8 = platform::path(folder.wstring()).string();
    std::vector<char*> argv = {command.data(), utf8.data(), nullptr};
    pid_t pid = -1;
    if (const int result = posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ); result != 0) {
        return "Could not start xdg-open: " + std::string(std::strerror(result));
    };
    std::thread([pid] { (void)waitpid(pid, nullptr, 0); }).detach();
    return {};
}
std::atomic_bool g_clipboard_unavailable{false};

std::string find_executable(const char* name)
{
#ifdef __linux__
    if (!name || !name[0]) return {};
    if (const char* path_env = std::getenv("PATH"); path_env && path_env[0]) {
        const std::string_view paths(path_env);
        size_t start = 0;
        while (start <= paths.size()) {
            const size_t sep = paths.find(':', start);
            const std::string_view dir = sep == std::string_view::npos
                ? paths.substr(start) : paths.substr(start, sep - start);
            if (!dir.empty()) {
                std::string candidate(dir);
                if (candidate.back() != '/') candidate.push_back('/');
                candidate += name;
                if (access(candidate.c_str(), X_OK) == 0) return candidate;
            }
            if (sep == std::string_view::npos) break;
            start = sep + 1;
        }
    }
    for (const char* fallback_dir : {"/usr/bin/", "/usr/local/bin/"}) {
        std::string candidate = std::string(fallback_dir) + name;
        if (access(candidate.c_str(), X_OK) == 0) return candidate;
    }
#endif
    return {};
}

std::string run_clipboard_tool(const std::string& exe, const std::vector<std::string>& args, bool& available)
{
#ifdef __linux__
    if (exe.empty()) return {};
    int channel[2];
    if (pipe(channel) != 0) return {};
    (void)fcntl(channel[0], F_SETFL, O_NONBLOCK);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, channel[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, channel[0]);
    posix_spawn_file_actions_addclose(&actions, channel[1]);

    std::vector<std::string> owned;
    owned.reserve(1 + args.size());
    owned.push_back(exe);
    for (const auto& arg : args) owned.push_back(arg);
    std::vector<char*> argv;
    argv.reserve(owned.size() + 1);
    for (auto& item : owned) argv.push_back(item.data());
    argv.push_back(nullptr);

    pid_t pid = -1;
    const int spawn_err = posix_spawn(&pid, exe.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(channel[1]);
    if (spawn_err != 0) {
        close(channel[0]);
        return {};
    }
    available = true;

    std::string text;
    char buffer[1024];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    bool timed_out = false;
    while (text.size() < 4096) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timed_out = true;
            break;
        }
        const int wait_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        pollfd pfd{channel[0], POLLIN, 0};
        const int ready = poll(&pfd, 1, std::max(1, wait_ms));
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) {
            timed_out = true;
            break;
        }
        const ssize_t got = read(channel[0], buffer, std::min(sizeof buffer, 4096 - text.size()));
        if (got > 0) {
            text.append(buffer, static_cast<size_t>(got));
        } else if (got == 0) {
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            break;
        }
    }
    close(channel[0]);
    if (timed_out) (void)kill(pid, SIGKILL);
    int exit_code = 0;
    while (waitpid(pid, &exit_code, 0) < 0 && errno == EINTR) {}
    if (timed_out || !WIFEXITED(exit_code) || WEXITSTATUS(exit_code) != 0) return {};
    return text;
#else
    (void)exe; (void)args; (void)available;
    return {};
#endif
}

std::string read_klipper_clipboard(bool& available)
{
#ifdef __linux__
    dbus_threads_init_default();
    DBusError err;
    dbus_error_init(&err);
    DBusConnection* bus = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!bus) {
        dbus_error_free(&err);
        std::string addr;
        if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && xdg[0]) {
            addr = std::string("unix:path=") + xdg + "/bus";
        } else {
            addr = "unix:path=/run/user/" + std::to_string(geteuid()) + "/bus";
        }
        dbus_error_init(&err);
        bus = dbus_connection_open_private(addr.c_str(), &err);
        if (bus && !dbus_bus_register(bus, &err)) {
            dbus_connection_close(bus);
            dbus_connection_unref(bus);
            bus = nullptr;
        }
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
    }
    if (!bus) return {};
    dbus_connection_set_exit_on_disconnect(bus, FALSE);

    std::string text;
    DBusMessage* msg = dbus_message_new_method_call(
        "org.kde.klipper", "/klipper", "org.kde.klipper.klipper", "getClipboardContents");
    if (msg) {
        dbus_error_init(&err);
        DBusMessage* reply = dbus_connection_send_with_reply_and_block(bus, msg, 300, &err);
        if (reply) {
            available = true;
            DBusMessageIter iter;
            if (dbus_message_iter_init(reply, &iter) &&
                dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_STRING) {
                const char* raw = nullptr;
                dbus_message_iter_get_basic(&iter, &raw);
                if (raw) text.assign(raw, strnlen(raw, 4096));
            }
            dbus_message_unref(reply);
        }
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        dbus_message_unref(msg);
    }
    dbus_connection_close(bus);
    dbus_connection_unref(bus);
    return text;
#else
    (void)available;
    return {};
#endif
}

std::string clipboard_text()
{
#ifdef __linux__
    const char* wayland_env = std::getenv("WAYLAND_DISPLAY");
    const char* x11_env = std::getenv("DISPLAY");
    const bool wayland_session = wayland_env && wayland_env[0] != '\0';
    const bool x11_session = x11_env && x11_env[0] != '\0';

    bool any_backend = false;
    auto finish = [&](std::string text) -> std::string {
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        if (!text.empty()) g_clipboard_unavailable.store(false, std::memory_order_relaxed);
        return text;
    };

    auto try_wl_paste = [&]() -> std::string {
        return finish(run_clipboard_tool(find_executable("wl-paste"), {"--no-newline"}, any_backend));
    };
    auto try_xclip = [&]() -> std::string {
        return finish(run_clipboard_tool(find_executable("xclip"), {"-selection", "clipboard", "-out"}, any_backend));
    };
    auto try_xsel = [&]() -> std::string {
        return finish(run_clipboard_tool(find_executable("xsel"), {"--clipboard", "--output"}, any_backend));
    };
    auto try_klipper = [&]() -> std::string {
        return finish(read_klipper_clipboard(any_backend));
    };

    if (wayland_session) {
        if (auto t = try_wl_paste(); !t.empty()) return t;
        if (auto t = try_klipper(); !t.empty()) return t;
        if (x11_session) {
            if (auto t = try_xclip(); !t.empty()) return t;
            if (auto t = try_xsel(); !t.empty()) return t;
        }
    } else {
        if (x11_session) {
            if (auto t = try_xclip(); !t.empty()) return t;
            if (auto t = try_xsel(); !t.empty()) return t;
        }
        if (auto t = try_klipper(); !t.empty()) return t;
        if (auto t = try_wl_paste(); !t.empty()) return t;
    }

    g_clipboard_unavailable.store(!any_backend, std::memory_order_relaxed);
    if (!any_backend) {
        log_line("custom-radio: clipboard unavailable (no wl-paste, xclip, xsel, or KDE Klipper D-Bus service found)");
    }
    return {};
#else
    return {};
#endif
}

Runtime::Runtime(const std::filesystem::path& folder, const sr_output& out,
                 const platform::AudioOps& sound, const NativeBlock& input)
    : data(folder), links_root(folder), block(input), output(out), audio(sound)
{
    plex_slots.fill(-1);
    subsonic_slots.fill(-1);
    info.size = sizeof(info);
    info.abi = SR_ABI;
    copy_text(info.status, "Starting music library");
}

Runtime::~Runtime()
{
    stopping = true;
    logo_quit.store(true);
    if (logo_worker.joinable()) logo_worker.join();
    ad_break.cancel();
    g_engine.set_ad_hold(false);
    remember_position(true);
    music.stop();
    if (menu) menu->close(menu->begin_tick(platform::ticks()));
    // Stop the playback worker before tearing down providers, loudness, and game audio
    // so the worker thread cannot call into already-stopped subsystems.
    if (engine_ready) g_engine.stop();
    artwork.stop();
    lyrics.stop();
    level_stop();
    yt_stop();
    plex_stop();
    subsonic_stop();
    spotify_stop();
    game_audio_uninstall();
    platform::remove_audio_ops(&audio);
}

void Runtime::load_state()
{
    std::string text;
    if (!menu::read_file(data / "state.ini", text)) return;
    auto trim_ws = [](std::string value) {
        const size_t a = value.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return std::string{};
        const size_t b = value.find_last_not_of(" \t\r\n");
        return value.substr(a, b - a + 1);
    };
    for_each_config_line(text, [this, &trim_ws](const std::string& raw) {
        const auto line = trim_ws(raw);
        const auto equal = line.find('=');
        if (line.empty() || equal == std::string::npos || equal + 1 >= line.size() || line.front() == ';') return;
        const auto name = lower_name(trim_ws(line.substr(0, equal)));
        const auto val = trim_ws(line.substr(equal + 1));
        if (name == "last_custom") last_custom = std::atoi(val.c_str()) != 0;
        else if (name == "custom_source") saved_name = val;
        else if (name == "custom_source_id") saved_id = val;
        else if (name == "custom_station") saved_index = std::atoi(val.c_str());
        else if (name == "resume_source") resume_source = val;
        else if (name == "resume_song") resume_song = val;
        else if (name == "resume_pos") {
            const double p = std::atof(val.c_str());
            resume_pos = std::isfinite(p) && p > 0.0 ? p : 0.0;
        }
        else if (name == "station_previous") station_prev_id = val;
        else if (name == "station_current") station_cur_id = val;
    });
}

void Runtime::save_state(const char*)
{
    std::string content;
    if (!saved_id.empty()) content += "custom_source_id=" + saved_id + "\n";
    if (!resume_source.empty() && !resume_song.empty()) {
        char pos_buf[32]{};
        std::snprintf(pos_buf, sizeof pos_buf, "%.1f", resume_pos);
        content += "resume_source=" + resume_source + "\nresume_song=" + resume_song + "\nresume_pos=" + pos_buf + "\n";
    }
    if (!station_prev_id.empty()) content += "station_previous=" + station_prev_id + "\n";
    if (!station_cur_id.empty()) content += "station_current=" + station_cur_id + "\n";
    content += "; GTA6 Custom Radio state\nlast_custom=" + std::to_string(last_custom ? 1 : 0) +
               "\ncustom_station=" + std::to_string(saved_index) + "\ncustom_source=" + saved_name + "\n";
    std::string old, error;
    menu::read_file(data / "state.ini", old);
    if (!menu::replace_file(data / "state.ini", old, content, error)) log_line("custom-radio: %s", error.c_str());
}

void Runtime::remember_position(bool now)
{
    if (!g_cfg.remember_position || !engine_ready) return;
    int st = -1;
    std::wstring song;
    double pos = 0.0;
    if (!g_engine.now_song(st, song, pos) || st < 0 || static_cast<size_t>(st) >= ids.size() || ids[st].empty()) return;
    const std::string id = ids[st], key = platform::narrow(song);
    if (!now && id == resume_source && key == resume_song && std::fabs(pos - resume_pos) < 5.0) return;
    resume_source = id;
    resume_song = key;
    resume_pos = pos;
    save_state();
}

void Runtime::remember(int index, bool request)
{
    if (index < 0 || index >= static_cast<int>(ids.size())) return;
    saved_index = index;
    saved_id = ids[index];
    saved_name = platform::narrow(g_engine.station_name(index));
    pending_id.clear();
    if (request) g_engine.request_media();
    save_state();
}

// #171: a Custom station without a logo.png gets the cover of its first song that has one
// (saved as logo-from-songs.jpg in the data folder, picked up by the wheel's logo watcher).
void Runtime::try_logo_from_local(const std::vector<std::wstring>& files)
{
    bool expected = false;
    if (!logo_busy.compare_exchange_strong(expected, true)) return;
    struct Busy {
        std::atomic<bool>& flag;
        ~Busy() { flag.store(false); }
    } busy{logo_busy};
    if (logo_done.load(std::memory_order_acquire)) return;
    if (g_cfg.custom_logo.empty()) return;   // blank: the user picked the built-in artwork
    std::error_code ec;
    const auto out = data / "logo-from-songs.jpg";
    if (std::filesystem::is_regular_file(out, ec)) {
        logo_done.store(true, std::memory_order_release);
        return;
    }
    const auto user = data / g_cfg.custom_logo;
    if (std::filesystem::is_regular_file(user, ec) && std::filesystem::file_size(user, ec) > 0 && !ec) {
        logo_done.store(true, std::memory_order_release);
        return;
    }
    if (files.empty()) return;
    const size_t limit = std::min<size_t>(files.size(), 64);
    for (size_t i = 0; i < limit; ++i) {
        std::vector<std::uint8_t> rgba;
        if (!fm::song_cover_square(files[i], 256, true, rgba)) continue;
        const auto jpeg = fm::encode_square_jpeg(rgba, 256);
        if (jpeg.empty()) return;   // build without GdkPixbuf: no image encoding
        const auto part = platform::path(platform::path_text(out) + L".part");
        bool written = false;
        {
            std::ofstream stream{part, std::ios::binary | std::ios::trunc};
            stream.write(reinterpret_cast<const char*>(jpeg.data()),
                         static_cast<std::streamsize>(jpeg.size()));
            written = stream.good();
        }
        if (!written) {
            std::filesystem::remove(part, ec);
            return;
        }
        std::filesystem::rename(part, out, ec);
        if (ec) {
            std::filesystem::remove(part, ec);
            return;
        }
        log_line("Custom Radio: station logo from the first song's cover (logo-from-songs.jpg)");
        logo_done.store(true, std::memory_order_release);
        return;
    }
}

// #171 for YouTube sources: the first song's video picture (hqdefault.jpg, cropped to the cover
// between its bars) becomes the station's logo-from-songs.jpg. Downloaded on a thread of its own.
void Runtime::try_logo_from_youtube(const std::string& video_id)
{
    if (video_id.size() != 11 ||
        video_id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") != std::string::npos)
        return;
    if (logo_done.load(std::memory_order_acquire) || logo_youtube_tried) return;
    if (g_cfg.custom_logo.empty()) return;
    std::error_code ec;
    const auto out = data / "logo-from-songs.jpg";
    if (std::filesystem::is_regular_file(out, ec)) {
        logo_done.store(true, std::memory_order_release);
        return;
    }
    const auto user = data / g_cfg.custom_logo;
    if (std::filesystem::is_regular_file(user, ec) && std::filesystem::file_size(user, ec) > 0 && !ec) {
        logo_done.store(true, std::memory_order_release);
        return;
    }
    bool expected = false;
    if (!logo_busy.compare_exchange_strong(expected, true)) return;
    logo_youtube_tried = true;
    if (logo_worker.joinable()) logo_worker.join();
    logo_worker = std::thread([this, video_id] {
        struct Busy {
            std::atomic<bool>& flag;
            ~Busy() { flag.store(false); }
        } busy{logo_busy};
        server::Get get;
        get.url = "https://i.ytimg.com/vi/" + video_id + "/hqdefault.jpg";
        get.agent = L"GTA6CustomRadio/2.1.1";
        get.receive_ms = 8000;
        get.follow_redirects = true;
        get.quit = &logo_quit;
        std::string body;
        const unsigned long status = server::http_get(get, &body);
        if (status != 200 || body.empty() || logo_quit.load()) return;
        std::vector<std::uint8_t> rgba;
        const std::vector<std::uint8_t> picture(body.begin(), body.end());
        if (!fm::cover_square(picture, 256, 0.75f, rgba)) return;
        const auto jpeg = fm::encode_square_jpeg(rgba, 256);
        if (jpeg.empty()) return;
        std::error_code ec;
        const auto out = data / "logo-from-songs.jpg";
        const auto part = platform::path(platform::path_text(out) + L".part");
        bool written = false;
        {
            std::ofstream stream{part, std::ios::binary | std::ios::trunc};
            stream.write(reinterpret_cast<const char*>(jpeg.data()),
                         static_cast<std::streamsize>(jpeg.size()));
            written = stream.good();
        }
        if (!written) {
            std::filesystem::remove(part, ec);
            return;
        }
        std::filesystem::rename(part, out, ec);
        if (ec) {
            std::filesystem::remove(part, ec);
            return;
        }
        log_line("Custom Radio: station logo from the first YouTube song's picture (logo-from-songs.jpg)");
        logo_done.store(true, std::memory_order_release);
    });
}

#include "stations_runtime.inc"

void Runtime::build_sources()
{
    const auto youtube_txt = data / "youtube.txt";
    {
        const auto folder = module_folder();
        if (!folder.empty()) migrate_youtube_file(youtube_txt, folder / "youtube.txt");
        std::string current;
        if (!menu::read_file(youtube_txt, current)) {
            create_if_missing(youtube_txt, kDefaultYoutube);
            menu::read_file(youtube_txt, current);
        }
        // Replace only the early port placeholder; user-edited link files stay untouched.
        if (current == kPlaceholderYoutube) {
            std::ofstream out(youtube_txt, std::ios::binary | std::ios::trunc);
            if (out) out << kDefaultYoutube;
        }
    }
    youtube_txt_mtime = file_mtime(youtube_txt);
    create_if_missing(data / "plex.txt", "# Plex settings\nserver =\ntoken =\ncache_mb = 2048\n# playlist name or library\n");
    create_if_missing(data / "subsonic.ini", kDefaultSubsonicIni);
    std::vector<fm::Station> stations;
    const size_t max_slots = std::min<size_t>(RadioEngine::kMaxStations, ids.size());
    auto has_room = [&] { return stations.size() < max_slots; };
    const std::wstring local = platform::path_text(links_sources().music_path());
    const std::wstring data_root = platform::path_text(data);
    std::vector<std::wstring> files = music.scan(local);
    {
        fm::Station local_station;
        local_station.name = L"Local Music";
        stations.push_back(std::move(local_station));
    }
    ids[0] = "local";
    slot_kinds[0] = SlotKind::local;
    auto add_app = [&](const wchar_t* name, int media) {
        if (!has_room()) return;
        fm::Station app_station;
        app_station.name = name;
        app_station.media = media;
        stations.push_back(std::move(app_station));
        const size_t slot = stations.size() - 1;
        ids[slot] = media == 1 ? "spotify" : media == 2 ? "apple" : media == 4 ? "media_app" : "tidal";
        slot_kinds[slot] = media == 1 ? SlotKind::spotify : media == 2 ? SlotKind::apple
                         : media == 4 ? SlotKind::media_app : SlotKind::tidal;
    };
    const bool spotify = g_cfg.spotify && (!g_cfg.hide_uninstalled || streaming_app_installed(1));
    const bool tidal = g_cfg.tidal && (!g_cfg.hide_uninstalled || streaming_app_installed(3));
    // Register all media app slots up front so toggling them live in the F2
    // menu works immediately without requiring a game restart; sync_sources() hides off slots.
    add_app(L"Spotify", 1);
    add_app(L"Apple Music", 2);
    add_app(L"TIDAL", 3);
    add_app(L"Media app", 4);
    startup_links = links_sources().load_links();
    startup_youtube_urls.clear();
    for (auto station : startup_links) {
        std::string key = native::youtube_key(station.url);
        if (!has_room()) {
            youtube_status.emplace(key, "No free slot");
            continue;
        }
        if (station.name.empty()) station.name = platform::widen("YouTube " + std::to_string(startup_youtube_urls.size() + 1));
        yt_cache_init(data_root, g_cfg.yt_cache_mb);
        const size_t slot = stations.size();
        youtube_slots.push_back(static_cast<int>(slot));
        startup_youtube_urls.push_back(station.url);
        stations.push_back(std::move(station));
        ids[slot] = opaque_id("yt:", key);
        slot_kinds[slot] = SlotKind::youtube;
        known_youtube.push_back(key);
        youtube_status.emplace(key, g_cfg.youtube ? "Checking" : "Disabled");
    }
    startup_plex = links_sources().plex();
    startup_plex.config.dir = data_root;
    if (startup_plex.on()) {
        startup_plex.config.server = normalized_server(startup_plex.config.server);
        plex_scope = opaque_id("plex:", startup_plex.config.server) + ":";
        size_t i = 0;
        for (const std::string& name : startup_plex.sources) {
            if (i++ >= plex_slots.size() || name == "*" || !has_room()) continue;
            fm::Station s;
            s.name = platform::widen(lower_name(name) == "library" ? std::string("Plex Library") : name);
            s.url = "plex:" + name;
            s.youtube = true;
            stations.push_back(std::move(s));
            const size_t slot = stations.size() - 1;
            plex_slots[i - 1] = static_cast<int>(slot);
            ids[slot].clear();
            slot_kinds[slot] = SlotKind::plex;
        }
    }
    startup_subsonic = links_sources().load_subsonic();
    startup_subsonic.dir = data_root;
    startup_subsonic_wanted = subsonic_sources(startup_subsonic);
    if (startup_subsonic.on()) {
        subsonic_scope = opaque_id("subsonic:", normalized_server(startup_subsonic.server)) + ":";
        size_t i = 0;
        for (const auto& wanted_source : startup_subsonic_wanted) {
            if (i++ >= subsonic_slots.size() || wanted_source.kind == SubsonicSource::all_playlists || !has_room()) continue;
            fm::Station s;
            s.name = platform::widen(wanted_source.name);
            s.url = "subsonic:" + (wanted_source.key.empty() ? "name:" + wanted_source.name : wanted_source.key);
            s.youtube = true;
            stations.push_back(std::move(s));
            const size_t slot = stations.size() - 1;
            subsonic_slots[i - 1] = static_cast<int>(slot);
            ids[slot].clear();
            slot_kinds[slot] = SlotKind::subsonic;
        }
    }
    create_if_missing(data / "streams.txt",
        "# Live radio streams: one Name=https://... URL per line.\n"
        "# AAC and HLS (m3u8) are supported. Restart the game after editing.\n");
    for (auto& station : load_streams(data / "streams.txt")) {
        if (!has_room()) {
            log_line("custom-radio: source limit reached; remaining live streams were not added");
            break;
        }
        const size_t slot = stations.size();
        ids[slot] = opaque_id("stream:", station.url);
        slot_kinds[slot] = SlotKind::stream;
        stations.push_back(std::move(station));
    }
    prepare_stations(stations);
    level_start(&log_line, data_root, {g_cfg.level_songs, g_cfg.level_target, g_cfg.level_album}, files);
    auto slot_enabled = [&](int idx) -> bool {
        if (idx < 0 || idx >= static_cast<int>(stations.size())) return false;
        return slot_wanted(idx);
    };
    // Resolve numeric start_station against enabled/visible sources so disabled
    // media slots (Spotify/Apple Music/TIDAL) never shift start_station configs.
    std::vector<int> visible_slots;
    visible_slots.reserve(stations.size());
    for (int i = 0; i < static_cast<int>(stations.size()); ++i) {
        if (slot_enabled(i)) visible_slots.push_back(i);
    }
    int start = 0;
    if (!visible_slots.empty()) {
        const int want = std::clamp(g_cfg.start_station, 0, static_cast<int>(visible_slots.size()) - 1);
        start = visible_slots[static_cast<size_t>(want)];
    }
    if (!saved_id.empty()) {
        const auto match = std::find(ids.begin(), ids.end(), saved_id);
        if (match != ids.end()) start = static_cast<int>(std::distance(ids.begin(), match));
        else if (saved_id == "local" || !pending_id.empty() ||
                 (!plex_scope.empty() && saved_id.starts_with(plex_scope)) ||
                 (!subsonic_scope.empty() && saved_id.starts_with(subsonic_scope)))
            pending_id = saved_id;
    }
    if (saved_index >= 0 && saved_index < static_cast<int>(stations.size()) && saved_id.empty() &&
        (saved_name.empty() || saved_name == platform::narrow(stations[saved_index].name))) start = saved_index;
    if (!slot_enabled(start)) {
        start = 0;
        for (int i = 0; i < static_cast<int>(stations.size()); ++i) {
            if (slot_enabled(i)) {
                start = i;
                break;
            }
        }
    }
    try_logo_from_local(files);
    music.start(local, [this](auto paths) {
        try_logo_from_local(paths);
        level_add_files(paths);
        g_engine.set_files(std::move(paths));
    });
    if (g_cfg.remember_position && !resume_song.empty() && start >= 0 &&
        static_cast<size_t>(start) < ids.size() && resume_source == ids[start]) {
        g_engine.set_resume(start, platform::widen(resume_song), resume_pos);
        log_line("custom-radio: remember position: starts on the song you were on, at %u:%02u",
                 static_cast<unsigned>(resume_pos) / 60, static_cast<unsigned>(resume_pos) % 60);
    }
    g_engine.start(&log_line, std::move(stations), std::move(files), g_cfg.shuffle, g_cfg.volume, start);
    apply_extra_station_settings();
    g_engine.set_radio_clock(g_cfg.radio_clock);
    g_engine.set_repeat_count(g_cfg.repeat_count);
    g_engine.set_crossfade_ms(g_cfg.crossfade_ms);
    g_engine.set_eq_preset(g_cfg.eq_preset);
    engine_ready = true;
    sync_sources(false);
    if (!saved_id.empty() && pending_id.empty() && slot_wanted(start)) remember(start);
    yt_set_preload(g_cfg.yt_preload, g_cfg.yt_preload_songs, g_cfg.yt_preload_mb);
    if (g_cfg.youtube) start_youtube_if_needed();
    if (g_cfg.plex) start_plex_if_needed();
    if (g_cfg.subsonic) start_subsonic_if_needed();
    SpotifyConfig preferences;
    preferences.player = g_cfg.spotify_player;
    preferences.launch = g_cfg.spotify_launch;
    preferences.apple_player = g_cfg.apple_music_player;
    preferences.apple_launch = g_cfg.apple_music_launch;
    preferences.tidal_launch = g_cfg.tidal_launch;
    spotify_set_available(spotify, g_cfg.apple_music, tidal, g_cfg.media_app);
    spotify_start(&log_line, preferences);
    spotcap_set_boost_db(g_cfg.spotify_boost);
    spotcap_set_apple_boost_db(g_cfg.apple_music_boost);
    game_feed_set_boost_db(g_cfg.music_boost);
}

void Runtime::start_youtube_if_needed()
{
    if (youtube_started) return;
    std::vector<int> active_slots;
    std::vector<std::string> active_urls;
    for (size_t i = 0; i < youtube_slots.size() && i < startup_youtube_urls.size(); ++i) {
        const int slot = youtube_slots[i];
        if (slot < 0 || slot >= static_cast<int>(slot_removed.size()) || slot_removed[slot]) continue;
        active_slots.push_back(slot);
        active_urls.push_back(startup_youtube_urls[i]);
        const auto key = native::youtube_key(startup_youtube_urls[i]);
        youtube_ticket[key] = ++next_ticket;
        youtube_status[key] = "Checking";
    }
    if (active_urls.empty()) return;
    youtube_started = true;
    YtConfig config{platform::path_text(data), g_cfg.yt_auto_download, g_cfg.yt_auto_update, g_cfg.yt_cache_mb};
    yt_start(&log_line, config, active_urls, [this, active_slots, active_urls](int index, std::vector<YtTrack> list) {
        if (index < 0 || index >= static_cast<int>(active_slots.size())) return;
        std::lock_guard lock(pending_mutex);
        pending.push_back({List::youtube, active_slots[index], {}, opaque_id("yt:", native::youtube_key(active_urls[index])), native::youtube_key(active_urls[index]), active_urls[index], std::move(list)});
    });
}

void Runtime::start_plex_if_needed()
{
    if (plex_started || !startup_plex.on()) return;
    plex_started = true;
    plex_start(&log_line, startup_plex.config, startup_plex.sources, [this](int index, std::string name, std::vector<YtTrack> list, std::string key) {
        List item{};
        item.kind = List::plex;
        item.slot = index >= 0 && index < static_cast<int>(plex_slots.size()) ? plex_slots[index] : -1;
        item.name = std::move(name);
        item.id = key.empty() ? std::string() : plex_scope + opaque_id("list:", key);
        item.tracks = std::move(list);
        std::lock_guard lock(pending_mutex);
        if (item.slot >= 0 || !item.tracks.empty()) pending.push_back(std::move(item));
    });
}

void Runtime::start_subsonic_if_needed()
{
    if (subsonic_started || !startup_subsonic.on()) return;
    subsonic_started = true;
    subsonic_start(&log_line, startup_subsonic, startup_subsonic_wanted, [this](int index, std::string name, std::vector<YtTrack> list, std::string key) {
        List item{};
        item.kind = List::subsonic;
        item.slot = index >= 0 && index < static_cast<int>(subsonic_slots.size()) ? subsonic_slots[index] : -1;
        item.name = std::move(name);
        item.id = key.empty() ? std::string() : subsonic_scope + opaque_id("list:", key);
        item.tracks = std::move(list);
        std::lock_guard lock(pending_mutex);
        if (item.slot >= 0 || !item.tracks.empty()) pending.push_back(std::move(item));
    });
}

void Runtime::sync_sources(bool bootstrap_providers)
{
    const bool want_spotify = g_cfg.spotify && (!g_cfg.hide_uninstalled || streaming_app_installed(1));
    const bool want_apple = g_cfg.apple_music;
    const bool want_tidal = g_cfg.tidal && (!g_cfg.hide_uninstalled || streaming_app_installed(3));
    spotify_set_available(want_spotify, want_apple, want_tidal, g_cfg.media_app);
    const int before = g_engine.station_index();
    const int total = std::min<int>(static_cast<int>(g_engine.station_count()), static_cast<int>(slot_kinds.size()));
    for (int index = 0; index < total; ++index) {
        if (slot_kinds[index] == SlotKind::none) continue;
        g_engine.set_station_off(index, !slot_wanted(index));
    }
    if (bootstrap_providers) {
        if (g_cfg.youtube) {
            start_youtube_if_needed();
            reconcile_youtube();
        }
        if (g_cfg.plex) start_plex_if_needed();
        if (g_cfg.subsonic) start_subsonic_if_needed();
    }
    const int after = g_engine.station_index();
    if (after != before && after >= 0 && !g_engine.station_off(after)) remember(after);
}

void Runtime::accept_lists()
{
    std::vector<List> items;
    {
        std::lock_guard lock(pending_mutex);
        items.swap(pending);
    }
    for (auto& item : items) {
        if (item.slot < 0 && !item.id.empty()) {
            const auto found = std::find(ids.begin(), ids.end(), item.id);
            if (found != ids.end()) item.slot = static_cast<int>(std::distance(ids.begin(), found));
        }
        if (item.kind == List::youtube) {
            std::string key = item.key.empty() ? native::youtube_key(item.url) : item.key;
            youtube_ticket.erase(key);
            if (item.tracks.empty()) {
                youtube_status[key] = "Failed";
            } else if (item.slot < 0 && !item.url.empty()) {
                if (can_add()) {
                    fm::Station station;
                    station.name = platform::widen(item.name.empty() ? std::string("YouTube") : item.name);
                    station.url = item.url;
                    station.youtube = !menu::youtube_identity(item.url).empty();
                    item.slot = add_source(std::move(station), item.id, SlotKind::youtube);
                    youtube_status[key] = item.slot >= 0 ? "Ready" : "No free slot";
                } else {
                    youtube_status[key] = "No free slot";
                }
            } else {
                youtube_status[key] = "Ready";
            }
        } else if (item.slot < 0 && !item.id.empty() && can_add()) {
            fm::Station station;
            station.name = platform::widen(item.name.empty() ? std::string("Playlist") : item.name);
            station.url = (item.kind == List::plex ? "plex:" : "subsonic:") + item.name;
            station.youtube = true;
            item.slot = add_source(std::move(station), item.id,
                                   item.kind == List::plex ? SlotKind::plex : SlotKind::subsonic);
        }
        if (item.slot < 0 || item.slot >= static_cast<int>(ids.size())) continue;
        if (g_cfg.remember_position && !resume_song.empty() && !item.id.empty() &&
            pending_id == item.id && resume_source == item.id) {
            g_engine.set_resume(item.slot, platform::widen(resume_song), resume_pos);
            log_line("custom-radio: remember position: starts on the song you were on, at %u:%02u",
                     static_cast<unsigned>(resume_pos) / 60, static_cast<unsigned>(resume_pos) % 60);
        }
        if (item.kind == List::youtube && !item.tracks.empty() &&
            menu::youtube_identity(item.url).rfind("https://youtu", 0) == 0)
            try_logo_from_youtube(item.tracks.front().id);
        tracks[item.slot] = item.tracks;
        g_engine.set_tracks(item.slot, std::move(item.tracks));
        if (!item.id.empty()) {
            ids[item.slot] = item.id;
            if (pending_id == item.id && g_engine.select_station(item.slot)) {
                remember(item.slot);
            }
        }
    }
}

void Runtime::publish(const sr_state& state)
{
    custom_selected = (state.flags & (SR_VALID | SR_SELECTED | SR_POWERED)) == (SR_VALID | SR_SELECTED | SR_POWERED);
    // Gameplay HUD (Now Playing card & lyrics) follows direct listening in the player's
    // own vehicle / headphones, mirroring upstream's g_custom_live; parked cars outside
    // and nearby world radios keep audio active without popping up on-foot HUD overlays.
    const bool direct_listening = custom_selected &&
        (state.flags & (SR_INTERIOR | SR_HEADPHONES | SR_PORTABLE)) != 0;
    const bool was = last_powered;
    last_powered = custom_selected;
    const bool running = !paused.load(std::memory_order_acquire) &&
        (state.flags & SR_PAUSED) == 0 &&
        (!g_cfg.pause_unfocused || (state.flags & SR_FOCUSED));
    const bool state_valid = (state.flags & SR_VALID) != 0;
    current_custom_hash = selected_custom_hash(state.reserved);
    if (!ad_break.active()) ad_hash = current_custom_hash;
    if (separate_stations && state_valid && custom_selected) {
        const std::uint32_t wheel = state.reserved;
        if (wheel != auto_car_wheel) auto_car_source = -1;
        if (!wheel_station_tracking) {
            wheel_station_tracking = true;
            current_wheel_station = static_cast<int>(wheel);
            const ExtraStation* ex = extra_for_wheel(wheel);
            station_cur_id = ex ? std::to_string(ex->id) : std::string();
        } else if (wheel != static_cast<std::uint32_t>(std::max(0, current_wheel_station))) {
            if (current_wheel_station > 0) {
                if (const ExtraStation* old = extra_for_wheel(static_cast<std::uint32_t>(current_wheel_station)))
                    station_prev_id = std::to_string(old->id);
                previous_wheel_station = current_wheel_station;
            } else if (wheel > 0) {
                station_prev_id = "custom";
            }
            current_wheel_station = static_cast<int>(wheel);
            const ExtraStation* ex = extra_for_wheel(wheel);
            station_cur_id = ex ? std::to_string(ex->id) : std::string();
            save_state();
        }
        int target = 0;
        if (auto_car_source >= 0) target = auto_car_source;
        else if (const ExtraStation* ex = extra_for_wheel(wheel)) target = extra_target_engine(*ex);
        if (target >= 0 && target < static_cast<int>(g_engine.station_count()) && !g_engine.station_off(target) &&
            g_engine.station_index() != target && g_engine.select_station(target)) {
            const SlotKind kind = slot_kinds[static_cast<size_t>(target)];
            if (kind == SlotKind::spotify || kind == SlotKind::apple || kind == SlotKind::tidal ||
                kind == SlotKind::media_app)
                g_engine.request_media();
            log_line("Custom Radio: station -> %s", platform::narrow(g_engine.station_name(target)).c_str());
        }
    }
    const bool standalone_spotify = g_cfg.wheel_mode && !game_feed_active && g_cfg.spotify;
    const bool wheel_spotify = g_cfg.wheel_mode && g_cfg.spotify;
    const bool spotify_source = spotify_source_active();
    float frame_dt = 1.0f / 60.0f;
    if (state.timestamp_ns > dialogue_at) {
        frame_dt = std::clamp(static_cast<float>(state.timestamp_ns - dialogue_at) / 1e9f, 0.0f, 0.25f);
    }
    dialogue_at = state.timestamp_ns;
    const bool tap = y_tap_pending;
    y_tap_pending = false;
    bool parked_ok = false;
    float parked_gain = 1.0f;
    if (state_valid) {
        const bool seated = vehicle.seated;
        const bool new_car = seated && (!last_seated || vehicle.lo != last_car_lo || vehicle.hi != last_car_hi);
        if (seated) {
            if (new_car) {
                last_car_lo = parked_car_lo = vehicle.lo;
                last_car_hi = parked_car_hi = vehicle.hi;
                exit_gesture = {};
                custom_was_live = false;
                if (standalone_spotify && g_cfg.spotify_auto_car) {
                    const int slot = spotify_slot();
                    if (slot >= 0) {
                        if (g_engine.station_index() != slot) g_engine.select_station(slot);
                        remember(slot, true);
                        if (!g_cfg.spotify_keep_pause) controls.set_user_paused(false);
                        if (separate_stations && slot >= 0) {
                            auto_car_source = slot;
                            auto_car_wheel = state.reserved;
                        }
                        log_line("spotify: selected on entering a vehicle");
                    }
                }
            }
            if (custom_selected) custom_was_live = true;
            if (!custom_selected && (exit_gesture.playing || exit_gesture.secondBy || exit_gesture.exitBy))
                exit_gesture = {};   // tuned away from Custom in the car
            last_seated = true;
        } else {
            last_seated = false;
        }
        const bool exit_allowed = wheel_spotify && g_cfg.spotify_exit_y && spotify_source;
        const bool eligible = exit_allowed && (seated ? custom_selected : custom_was_live);
        if (exit_allowed) {
            exit_gesture.update(platform::ticks(), tap, seated, new_car, eligible, g_cfg.spotify_double_tap);
        } else if (exit_gesture.playing || exit_gesture.secondBy || exit_gesture.exitBy) {
            exit_gesture = {};
        }
        if (!seated && exit_allowed && exit_gesture.playing && (parked_car_lo | parked_car_hi)) {
            float distance_gain = 0.0f;
            if (native_entity_exists && native_entity_coords && block.native) {
                if (parked_car_in_range(state.listener.x, state.listener.y, state.listener.z, distance_gain)) {
                    parked_ok = true;
                    parked_distance_gain = distance_gain;
                } else {
                    exit_gesture = {};   // gone or out of range: forget the parked car
                }
            } else if (vehicle.valid && vehicle.kind == 1 &&
                       vehicle.lo == parked_car_lo && vehicle.hi == parked_car_hi) {
                parked_ok = true;
                parked_distance_gain = 1.0f;
                parked_x = state.source.x;
                parked_y = state.source.y;
                parked_z = state.source.z;
            }
        }
    } else if (exit_gesture.playing || exit_gesture.secondBy || exit_gesture.exitBy) {
        exit_gesture = {};
    }
    const bool parked_spotify = wheel_spotify && spotify_source && !vehicle.seated;
    if (parked_spotify) {
        const float timer_gain = parking_timer.update(
            static_cast<std::uint32_t>(platform::ticks()), parked_ok,
            state_valid && running && !controls.user_paused(), g_cfg.spotify_parked_seconds);
        if (parked_ok) {
            if (g_cfg.spotify_parked_seconds > 0 && timer_gain <= 0.0001f) {
                exit_gesture = {};
                parked_ok = false;
            } else {
                parked_gain = timer_gain * cabin_door_factor() * parked_distance_gain;
            }
        }
    } else {
        parking_timer = {};
    }
    bool ring_capture_ok = false;
    if (parked_spotify && game_feed_active && spotify_source) {
        const SpotifyState sp = spotify_state();
        ring_capture_ok = sp.target == 1 && sp.found && sp.desktop_app && !spotcap_failed(1);
    }
    const bool want_parked_ring = parked_spotify && parked_ok && ring_capture_ok;
    if (!want_parked_ring) parked_ring_failed = false;
    if (parked_ring_active && !g_engine.parked_speaker_active()) {
        // The engine rejected the local output or stopped the parked speaker; always hand the
        // game's audio ring back so the title's readers are not left muted.
        game_feed_end_parked(true);
        parked_ring_active = false;
        parked_ring_failed = true;
        log_line("spotify: parked speaker stopped; game sound resumed");
    }
    if (parked_spotify && parked_ok) g_engine.request_media();
    if (want_parked_ring && !parked_ring_failed) {
        if (!parked_ring_active) {
            unsigned depth = 0;
            if (game_feed_begin_parked(&depth)) {
                parked_ring_active = true;
                g_engine.set_parked_speaker(true);
                log_line("spotify: parked speaker active (%u frames buffered)", depth);
            }
        }
    } else if (parked_ring_active) {
        g_engine.set_parked_speaker(false);
        game_feed_end_parked(true);
        parked_ring_active = false;
        log_line("spotify: parked speaker handed back to the game");
    }
    // Spotify dialogue/call/cutscene lowering (direct, parked and captured Spotify alike).
    const bool spotify_follow_dialogue = g_cfg.wheel_mode && spotify_source &&
        (g_cfg.spotify_dialogue_volume < 100 || g_cfg.spotify_call_volume < 100 ||
         g_cfg.spotify_cutscene_volume < 100) &&
        (custom_selected || (parked_spotify && parked_ok));
    const bool in_call = (state.flags & SR_CALL) != 0;
    const bool in_scene = !in_call && (state.flags & SR_CINEMATIC) != 0;
    const bool in_speech = !in_call && !in_scene && (state.flags & SR_DIALOGUE) != 0;
    const fm::FadeTimes fade{g_cfg.spotify_fade_ms,
        fm::hold_after(in_speech, g_cfg.spotify_hold_ms, g_cfg.speech_hold_ms),
        g_cfg.spotify_recovery_ms, 10000};
    const bool was_low = spotify_duck.low();
    const int old_request = spotify_duck.requested;
    const float spotify_speech_gain = spotify_duck.mix(spotify_follow_dialogue, frame_dt, [&] {
        return fm::SpotifyDialogue::choose(in_call, in_scene, in_speech,
            g_cfg.spotify_call_volume, g_cfg.spotify_cutscene_volume, g_cfg.spotify_dialogue_volume);
    }, fade);
    if (spotify_duck.requested >= 0 && spotify_duck.requested < 100 &&
        (!was_low || (old_request >= 0 && old_request != spotify_duck.requested))) {
        log_line("spotify: dialogue lowering volume (%s, %d%%)",
                 in_call ? "call" : in_scene ? "cutscene" : "dialogue", spotify_duck.requested);
    } else if (was_low && !spotify_duck.low()) {
        log_line("spotify: dialogue normal volume");
    }
    g_engine.set_spotify_dialogue_gain(spotify_speech_gain);
    SpatialParams placement{};
    if (game_feed_active) {
        const uint64_t now_ms = platform::ticks();
        const size_t count = std::min<size_t>(game_audio_station_count(), 32);
        const float custom_len = native_track_seconds(native_track_duration, 0xF60CF1EAu);
        const bool custom_changed = std::fabs(custom_len - last_custom_len) > 0.01f;
        if (custom_changed) last_custom_len = custom_len;
        // The title switches its hidden track (and the hook detects the handover) from Custom's
        // length, so keep that one current; the other station lengths only classify streams and
        // can refresh at 4 Hz instead of calling the title for every station every frame.
        if (!station_lengths_synced || now_ms - track_lengths_last >= 250) {
            track_lengths_last = now_ms;
            station_lengths.fill(0.0f);
            for (size_t i = 0; i < count; ++i)
                station_lengths[i] = native_track_seconds(native_track_duration, game_audio_station_hash(i));
            extra_lengths.fill(0.0f);
            for (size_t i = 0; i < extra_stations.size() && i < extra_lengths.size(); ++i)
                extra_lengths[i] = native_track_seconds(native_track_duration, extra_stations[i].hash);
            station_lengths_synced = true;
            game_audio_set_lengths(custom_len, station_lengths.data(), count);
            game_audio_set_custom_lengths(custom_len, extra_lengths.data(), extra_stations.size());
        } else if (custom_changed) {
            game_audio_set_lengths(custom_len, station_lengths.data(), count);
            game_audio_set_custom_lengths(custom_len, extra_lengths.data(), extra_stations.size());
        }
        if (custom_left_last == 0 || now_ms - custom_left_last >= 100) {
            custom_left_last = now_ms;
            game_audio_set_custom_left(native_track_left(current_custom_hash));
        }
        if (native_music_only && !ad_break.active() &&
            (music_only_last == 0 || now_ms - music_only_last >= 5000 || music_only_hash != ad_hash)) {
            set_music_only(true);
            if (!music_only_logged) {
                music_only_logged = true;
                log_line("Custom Radio: game-sound: Custom set to songs only (no ads or talk segments)");
            }
        }
        if (parked_ring_active) {
            const float dx = parked_x - state.listener.x;
            const float dy = parked_y - state.listener.y;
            const float dz = parked_z - state.listener.z;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float range = std::max(5.0f, g_cfg.outside_range);
            float rx = state.camera_right.x, ry = state.camera_right.y;
            const float rl = std::sqrt(rx * rx + ry * ry);
            if (rl > 0.001f) { rx /= rl; ry /= rl; } else { rx = 1.0f; ry = 0.0f; }
            const float fx = -ry, fy = rx;
            float behind = 0.0f;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len > 0.3f) {
                const float vx = dx / len, vy = dy / len;
                placement.pan = std::clamp((vx * fy - vy * fx) * std::clamp(len, 0.0f, 1.0f), -1.0f, 1.0f);
                behind = std::max(0.0f, -(vx * fx + vy * fy));
            }
            placement.active = true;
            placement.point = std::clamp(0.7f + d / 4.0f, 0.0f, 1.0f);
            placement.device = 0.4f;
            placement.muffle = std::min(1.0f, std::clamp(g_cfg.car_muffle, 0.0f, 1.0f) +
                                        0.25f * behind + 0.25f * std::min(1.0f, d / range));
            placement.room = d / (d + 4.0f);
            g_engine.set_spatial(placement);
        } else {
            g_engine.set_spatial(SpatialParams{});
        }
    } else {
        const bool exterior = (state.flags & (SR_INTERIOR | SR_HEADPHONES | SR_PORTABLE)) == 0;
        if (custom_selected && exterior && g_cfg.spatial_sound) {
            const bool speaker = (state.flags & SR_SPEAKER) != 0;
            const float dx = state.source.x - state.listener.x;
            const float dy = state.source.y - state.listener.y;
            const float dz = state.source.z - state.listener.z;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float range = std::max(5.0f, speaker ? g_cfg.radio_range : g_cfg.outside_range);
            float rx = state.camera_right.x, ry = state.camera_right.y;
            const float rl = std::sqrt(rx * rx + ry * ry);
            if (rl > 0.001f) { rx /= rl; ry /= rl; } else { rx = 1.0f; ry = 0.0f; }
            const float fx = -ry, fy = rx;
            float behind = 0.0f;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len > 0.3f) {
                const float vx = dx / len, vy = dy / len;
                placement.pan = std::clamp((vx * fy - vy * fx) * std::clamp(len, 0.0f, 1.0f), -1.0f, 1.0f);
                behind = std::max(0.0f, -(vx * fx + vy * fy));
            }
            placement.active = true;
            placement.point = std::clamp(0.7f + d / 4.0f, 0.0f, 1.0f);
            placement.device = speaker ? 1.0f : 0.4f;
            placement.muffle = std::min(1.0f,
                (speaker ? 0.0f : std::clamp(g_cfg.car_muffle, 0.0f, 1.0f)) +
                0.25f * behind + 0.25f * std::min(1.0f, d / range));
            placement.room = d / (d + 4.0f);
        }
        g_engine.set_spatial(placement);
    }
    // With game_sound, a world radio/car that picked Custom keeps a decoded stream running
    // even when the player's own radio is off or on another station. Keep the music feed
    // alive while that stream is heard, or its source buffers run dry and the game radio
    // crackles. This mirrors upstream's game_audio_custom_heard()/active logic.
    std::string world_genre = g_cfg.world_genre;
    for (char& ch : world_genre) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const bool world_mix_on = game_feed_active && g_cfg.wheel_mode &&
        !world_genre.empty() && world_genre != "none" && world_genre != "off" && world_genre != "0" &&
        (world_genre != "any" || g_cfg.world_share > 0 || g_cfg.car_share > 0 || g_cfg.place_share > 0);
    const bool heard = world_mix_on && game_audio_custom_heard(3500);
    // A short window tells whether a world radio is still actively reading Custom's stream.
    // The long 3500 ms holdover protects decoded feeds from running dry, but must not keep a
    // desktop streaming app playing after the player tunes away from Custom.
    const bool heard_now = world_mix_on && game_audio_custom_heard(250);
    const bool parked_here = parked_spotify && parked_ok;
    const bool custom_here = custom_selected || heard || parked_here;
    if (heard && !custom_selected && !heard_logged) {
        heard_logged = true;
        log_line("game-sound: Custom audio heard nearby; keeping the music feed active for world radios");
    }
    game_audio_set_custom_playing(custom_here);
    if (was != custom_selected && saved_id.empty() && g_engine.station_index() >= 0) remember(g_engine.station_index());
    const bool spotify_app = spotify_source;
    if (game_feed_active) {
        // The title's own radio mixer owns volume, speech ducking and spatialization.
        if (parked_ring_active) {
            g_engine.set_gain(parked_ok
                ? std::clamp(state.radio_volume, 0.0f, 1.0f) * parked_gain
                : 0.0f);
        } else if (parked_spotify && !ring_capture_ok) {
            g_engine.set_gain(parked_ok
                ? std::clamp(state.radio_volume, 0.0f, 1.0f) * parked_gain
                : 0.0f);
        } else {
            g_engine.set_gain(1.0f);
        }
    } else {
        // Own-player fallback: mirror the title's speech ducking for local music from the
        // SR_DIALOGUE flag (smooth attack, slower release). Spotify uses SpotifyDialogue instead.
        const bool speaking = (state.flags & SR_DIALOGUE) != 0;
        const float target_duck = speaking ? 0.35f : 1.0f;
        const float duck_tau = target_duck < dialogue_gain ? 0.15f : 0.45f;
        dialogue_gain += (target_duck - dialogue_gain) * (frame_dt > 0.0f ? 1.0f - std::exp(-frame_dt / duck_tau) : 1.0f);
        dialogue_gain = std::clamp(dialogue_gain, 0.35f, 1.0f);
        const float non_spotify_duck = spotify_app ? 1.0f : dialogue_gain;
        if (parked_spotify) {
            g_engine.set_gain(parked_ok
                ? std::clamp(state.radio_volume, 0.0f, 1.0f) * parked_gain * non_spotify_duck
                : 0.0f);
        } else {
            g_engine.set_gain(custom_selected
                ? std::clamp(state.receiver_volume, 0.0f, 1.0f) * std::clamp(state.radio_volume, 0.0f, 1.0f) *
                      non_spotify_duck
                : 0.0f);
        }
    }
    g_engine.set_clock_running(running);
    g_engine.heartbeat();
    bool audible = custom_here && running && !controls.user_paused();
    if (parked_spotify) audible = parked_ok && running && !controls.user_paused();
    g_engine.set_playing(audible);
    g_engine.set_media_active(custom_selected || heard_now || parked_here);
    if (was && !custom_selected && !heard_now && !parked_here && g_logging_enabled.load(std::memory_order_relaxed))
        log_line("media: player tuned away from Custom; stopping the desktop app");
    {
        const unsigned seq = g_engine.now_playing_seq();
        if (seq != beat_seq) {
            beat_seq = seq;
            if (game_feed_active) game_feed_new_song();
        }
    }
    // Ad/news breaks (#106): while Custom plays through the game, the game can play its own advert
    // or news bulletin between our songs. The roll runs once per song near its end; an active break
    // owns the hold and songs-only switch until it ends or is dropped.
    if (!game_feed_active && ad_break.active()) cancel_ad_break();
    const int ad_engine_station = g_engine.station_index();
    if (ad_break.active() && (ad_hash != current_custom_hash || ad_engine_station != ad_station)) {
        log_line("break: dropped (source or station changed)");
        cancel_ad_break();
    }
    ad_tuned = game_feed_active && g_cfg.wheel_mode && custom_selected &&
               (state.flags & SR_INTERIOR) != 0;
    ad_break.set_chance(g_cfg.ad_breaks);
    {
        double ad_dt = 1.0 / 60.0;
        if (ad_last_ns && state.timestamp_ns > ad_last_ns)
            ad_dt = std::clamp(static_cast<double>(state.timestamp_ns - ad_last_ns) / 1e9, 0.0, 0.25);
        if (state.timestamp_ns) ad_last_ns = state.timestamp_ns;
        double ad_pos = 0.0, ad_len = 0.0;
        g_engine.now_timing(ad_pos, ad_len);
        const bool ad_ready = native_music_only && native_track_sound && native_skip_forward &&
                              native_track_duration && native_track_remaining && block.native;
        const bool ad_was_active = ad_break.active();
        ad_break.tick(ad_dt, ad_tuned && running && !controls.user_paused(), ad_pos, ad_len,
                      g_engine.now_playing_seq(), ad_ready);
        if (!ad_was_active && ad_break.active()) ad_station = ad_engine_station;
        else if (!ad_break.active()) ad_station = -1;
    }
    accept_lists();
    const uint64_t remember_now = platform::ticks();
    if (remember_now >= last_remember_pos) {
        last_remember_pos = remember_now + 10000;
        if (audible) remember_position(false);
    }
    const int current = g_engine.station_index();
    if (current >= 0 && current < static_cast<int>(ids.size()) && current != last_preload) {
        const auto tracks_it = tracks.find(current);
        if (g_engine.media_source(current) == false && tracks_it != tracks.end()) {
            std::vector<std::string> upcoming;
            for (const auto& t : tracks_it->second) upcoming.push_back(t.id);
            if (ids[current].starts_with("yt:")) yt_preload(g_engine.station_name(current) == std::wstring() ? std::string{} : platform::narrow(g_engine.station_name(current)), upcoming);
        }
        last_preload = current;
    }
    const unsigned title_seq = g_engine.now_playing_seq();
    const bool title_changed = title_seq != cached_np_seq;
    if (title_changed) {
        cached_np = g_engine.now_playing();
        cached_np_key = std::to_string(title_seq) + ":" + cached_np.title;
        cached_np_seq = title_seq;
        cached_np_youtube.clear();
        int song_station = -1;
        std::wstring song_id;
        double song_pos = 0.0;
        if (g_engine.now_song(song_station, song_id, song_pos) && song_station >= 0 &&
            song_station < static_cast<int>(ids.size()) && ids[song_station].rfind("yt:", 0) == 0) {
            try {
                const std::string id = platform::narrow(song_id);
                if (id.size() == 11 &&
                    id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos)
                    cached_np_youtube = id;
            } catch (const std::range_error&) {
            }
        }
    }
    double pos_s = 0.0, len_s = 0.0;
    g_engine.now_timing(pos_s, len_s);
    if (last_title_seq == 0) last_title_seq = title_seq;
    else if (title_seq != last_title_seq) {
        skip_current = skip_pending.exchange(false);
        last_title_seq = title_seq;
    }
    if (skip_pending.load() && platform::ticks() - skip_request_ms > 5000) skip_pending.store(false);
    std::string lyric_line;
    if (g_cfg.lyrics && direct_listening) {
        lyric_line = lyrics.tick(cached_np.title, cached_np.artist, len_s, pos_s + g_cfg.lyrics_offset_ms / 1000.0);
    }
    const bool station_changed = !station_name_synced || station_name != g_cfg.station_name;
    if (station_changed) {
        station_name = g_cfg.station_name;
        station_name_synced = true;
    }
    const ExtraStation* active_extra = (separate_stations && custom_selected)
        ? extra_for_wheel(state.reserved) : nullptr;
    const std::string wanted_logo = active_extra && !active_extra->logo_file.empty()
        ? active_extra->logo_file : g_cfg.custom_logo;
    const bool logo_changed = !custom_logo_synced || custom_logo != wanted_logo;
    if (logo_changed) {
        custom_logo = wanted_logo;
        custom_logo_synced = true;
    }
    const bool base_logo_changed = !custom_logo_base_synced || custom_logo_base != g_cfg.custom_logo;
    if (base_logo_changed) {
        custom_logo_base = g_cfg.custom_logo;
        custom_logo_base_synced = true;
    }
    // The metadata label belongs to the station you are listening to: Custom's own name on
    // Custom, the station's name on a separate wheel station (upstream per-station names).
    std::string wanted_station = g_cfg.station_name;
    if (separate_stations && custom_selected) {
        if (const ExtraStation* ex = extra_for_wheel(state.reserved)) wanted_station = ex->name;
    }
    const bool active_station_changed = !active_station_synced || active_station != wanted_station;
    if (active_station_changed) {
        active_station = wanted_station;
        active_station_synced = true;
    }
    const int current_engine_station = g_engine.station_index();
    const bool current_station_visible = current_engine_station >= 0 && !g_engine.station_off(current_engine_station);
    std::lock_guard lock(info_mutex);
    if (title_changed) {
        copy_text(info.title, cached_np.title);
        copy_text(info.artist, cached_np.artist);
    }
    uint32_t source_media = 0;
    if (current_station_visible && current_engine_station < static_cast<int>(ids.size())) {
        const auto& id = ids[current_engine_station];
        if (id == "spotify") source_media = 1;
        else if (id == "apple") source_media = 2;
        else if (id == "tidal") source_media = 3;
        else if (id == "media_app") source_media = 4;
    }
    if (active_extra && !active_extra->logo_file.empty()) source_media = 0;
    info.source_media = source_media;
    playback.position = std::max(0.0, pos_s);
    playback.duration = std::max(0.0, len_s);
    playback.active = direct_listening ? 1u : 0u;
    playback.playing = audible ? 1u : 0u;
    playback.paused = (custom_selected && !audible) ? 1u : 0u;
    playback.source_index = current_station_visible
        ? static_cast<uint32_t>(std::max(0, g_engine.visible_pos(current_engine_station))) + 1u : 0u;
    playback.source_count = static_cast<uint32_t>(std::max(0, g_engine.visible_count()));
    if (extra_playback_dirty) {
        playback.extra_count = static_cast<uint32_t>(std::min<size_t>(extra_stations.size(), 90));
        for (size_t i = 0; i < 90; ++i) {
            if (i < extra_stations.size()) {
                playback.extra_hashes[i] = extra_stations[i].hash;
                const auto& extra = extra_stations[i];
                std::string display = extra.name;
                if (extra.is_group && extra.members.size() > 1) {
                    const int at = std::clamp(extra.active_member, 0, static_cast<int>(extra.members.size()) - 1);
                    display += " (" + std::to_string(at + 1) + " of " + std::to_string(extra.members.size()) + ")";
                }
                copy_text(playback.extra_names[i], display);
                copy_text(playback.extra_logos[i], extra.logo_file);
            } else {
                playback.extra_hashes[i] = 0;
                copy_text(playback.extra_names[i], "");
                copy_text(playback.extra_logos[i], "");
            }
        }
        extra_playback_dirty = false;
    }
    if (station_changed) copy_text(playback.station, station_name);
    if (active_station_changed) copy_text(playback.active_station, active_station);
    if (logo_changed) copy_text(playback.custom_logo, custom_logo);
    if (base_logo_changed) copy_text(playback.custom_logo_base, custom_logo_base);
    if (current_engine_station != cached_source_station || current_station_visible != cached_source_visible ||
        source_name_dirty) {
        cached_source_station = current_engine_station;
        cached_source_visible = current_station_visible;
        source_name_dirty = false;
        const std::string source_name = current_station_visible
            ? platform::narrow(g_engine.station_name(current_engine_station)) : std::string();
        copy_text(playback.source, source_name);
    }
    if (!cached_lyric_synced || lyric_line != cached_lyric) {
        cached_lyric = lyric_line;
        cached_lyric_synced = true;
        copy_text(playback.lyric, cached_lyric);
    }
    playback.show_now = static_cast<uint32_t>(std::clamp(g_cfg.now_playing, 0, 2));
    playback.show_skip = skip_current ? 1u : 0u;
    playback.show_lyrics = g_cfg.lyrics ? 1u : 0u;
    playback.show_song_bar = g_cfg.song_bar ? 1u : 0u;
    playback.lyrics_track = g_cfg.lyrics_track ? 1u : 0u;
    playback.wheel = (custom_selected && (state.flags & SR_WHEEL) != 0) ? 1u : 0u;
    playback.now_seconds = std::clamp(g_cfg.now_playing_seconds, 0.5f, 10.0f);
    playback.now_x = std::clamp(g_cfg.now_playing_x, 0.0f, 1.0f);
    playback.now_y = std::clamp(g_cfg.now_playing_y, 0.0f, 1.0f);
    playback.lyrics_x = std::clamp(g_cfg.lyrics_x, 0.0f, 1.0f);
    playback.lyrics_y = std::clamp(g_cfg.lyrics_y, 0.0f, 1.0f);
    playback.lyrics_size = std::clamp(g_cfg.lyrics_size, 0.008f, 0.08f);
    playback.bar_x = std::clamp(g_cfg.bar_x, 0.0f, 1.0f);
    playback.bar_y = std::clamp(g_cfg.bar_y, 0.0f, 1.0f);
    playback.bar_w = std::clamp(g_cfg.bar_w, 0.0f, 1.0f);
    playback.bar_h = std::clamp(g_cfg.bar_h, 0.0f, 0.2f);
    playback.bar_text = std::clamp(g_cfg.bar_text, 0.0f, 0.08f);
    playback.bar_color = g_cfg.bar_color;
    playback.lyrics_color = g_cfg.lyrics_color;
    playback.world_mode = !g_cfg.wheel_mode ? 0
        : (!game_feed_active || world_genre.empty() || world_genre == "none" || world_genre == "off" || world_genre == "0")
            ? 1
            : world_genre == "any" ? 2 : 0;
    playback.world_share = std::clamp(g_cfg.world_share, 0, 100);
    playback.car_share = g_cfg.car_share < 0 ? -1 : std::clamp(g_cfg.car_share, 0, 100);
    playback.place_share = g_cfg.place_share < 0 ? -1 : std::clamp(g_cfg.place_share, 0, 100);
    playback.place_music = g_cfg.place_music ? 1u : 0u;
    playback.wheel_cover = static_cast<uint32_t>(std::clamp(g_cfg.wheel_cover, 0, 2));
    {
        const std::uint32_t target_hash = double_tap_target_hash();
        std::uint32_t target_index = 0;
        for (size_t i = 0; i < extra_stations.size(); ++i)
            if (extra_stations[i].hash == target_hash) { target_index = static_cast<std::uint32_t>(i) + 1; break; }
        playback.double_tap = (g_cfg.double_tap_custom && target_hash) ? 1u : 0u;
        playback.double_tap_hash = target_hash;
        playback.double_tap_index = target_index;
        playback.show_custom = show_custom_effective ? 1u : 0u;
        playback.separate_stations = separate_stations ? 1u : 0u;
    }
    playback.club_lights = (g_cfg.club_lights && game_feed_active) ? 1u : 0u;
    {
        bool app_source = false;
        if (current_station_visible && current_engine_station < static_cast<int>(slot_kinds.size())) {
            const SlotKind kind = slot_kinds[static_cast<size_t>(current_engine_station)];
            app_source = kind == SlotKind::spotify || kind == SlotKind::apple ||
                         kind == SlotKind::tidal || kind == SlotKind::media_app;
        }
        playback.app_source = app_source ? 1u : 0u;
        playback.app_yours = (app_source && custom_selected && running && !controls.user_paused()) ? 1u : 0u;
    }
    for (size_t i = 0; i < 90; ++i) {
        playback.extra_objects[i] = 0;
        playback.extra_world_modes[i] = 1;
        playback.extra_world_shares[i] = -1;
        playback.extra_world_ready[i] = 0;
    }
    const std::uint32_t global_world_mode = (!g_cfg.wheel_mode || !game_feed_active)
        ? 1u : station_genre_mode(g_cfg.world_genre);
    const bool world_feeds_on = g_cfg.wheel_mode && game_feed_active;
    for (size_t i = 0; i < extra_stations.size() && i < 90; ++i) {
        ExtraStation& ex = extra_stations[i];
        if (controller && ex.object == 0) {
            std::uint32_t entry_hash = 0;
            std::uint64_t object = 0, settings = 0;
            radio_controller_station_entry(controller, i + 1, &entry_hash, &object, &settings);
            if (entry_hash == ex.hash) ex.object = object;
        }
        playback.extra_objects[i] = ex.object;
        const std::uint32_t mode = !world_feeds_on ? 1u
            : static_cast<std::uint32_t>(ex.own_world_mode >= 0 ? ex.own_world_mode : global_world_mode);
        const int share = std::clamp(ex.world_share >= 0 ? ex.world_share : g_cfg.world_share, 0, 100);
        playback.extra_world_modes[i] = mode;
        playback.extra_world_shares[i] = share;
        const int target = extra_target_engine(ex);
        const bool same_engine = target >= 0 && target == current_engine_station &&
                                 !g_engine.station_off(target);
        bool app_kind = false;
        if (target >= 0 && target < static_cast<int>(slot_kinds.size())) {
            const SlotKind k = slot_kinds[static_cast<size_t>(target)];
            app_kind = k == SlotKind::spotify || k == SlotKind::apple || k == SlotKind::tidal ||
                       k == SlotKind::media_app;
        }
        const bool app_ok = !app_kind || (custom_selected && running && !controls.user_paused());
        playback.extra_world_ready[i] = (separate_stations && ex.on_wheel && same_engine && app_ok &&
                                         mode != 1 && (mode == 0 || share > 0)) ? 1u : 0u;
    }
    playback.active_station_index = (separate_stations && custom_selected) ? state.reserved : 0;
    copy_text(playback.place_keep, g_cfg.place_keep);
    if (g_cfg.cover_art) {
        bool cover_ready = false;
        auto next_cover = artwork.tick(cached_np_key, cached_np.file, cached_np.art, cached_np.title, &cover_ready, cached_np_youtube);
        if (cover_ready) {
            if (!next_cover || (next_cover->encoded.empty() && next_cover->rgba.empty())) {
                cover.reset();
                cover_hash = 0;
                info.artwork_revision = 0;
            } else {
                const std::uint64_t next_hash = next_cover->content_hash;
                cover = std::move(next_cover);
                if (next_hash == 0 || next_hash != cover_hash || info.artwork_revision == 0) {
                    cover_hash = next_hash;
                    info.artwork_revision = ++artwork_rev_seq;
                }
            }
        }
    } else {
        cover.reset();
        cover_hash = 0;
        info.artwork_revision = 0;
    }
}

void Runtime::attach_controller(void* handle)
{
    controller = handle;
    sync_extra_stations();
}

std::uint32_t Runtime::selected_custom_hash(std::uint32_t wheel_index) const
{
    if (wheel_index > 0 && wheel_index <= extra_stations.size())
        return extra_stations[wheel_index - 1].hash;
    return 0xF60CF1EAu;
}

void Runtime::sync_extra_stations()
{
    show_custom_effective = g_cfg.show_custom || extra_stations.empty();
    extra_playback_dirty = true;
    std::vector<std::uint32_t> hashes;
    std::vector<std::uint8_t> visible;
    hashes.push_back(0xF60CF1EAu);
    visible.push_back(show_custom_effective ? 1 : 0);
    if (separate_stations) {
        for (const auto& extra : extra_stations) {
            hashes.push_back(extra.hash);
            visible.push_back(1);
        }
    }
    if (controller) {
        radio_controller_set_stations(controller, hashes.data(), visible.data(), hashes.size());
        std::vector<const char*> genres;
        genres.reserve(extra_stations.size());
        for (const auto& extra : extra_stations) genres.push_back(extra.world_genre.c_str());
        radio_controller_set_station_genres(controller, genres.data(), genres.size());
    }
    log_line("Custom Radio: stations on the radio wheel: %zu (separate stations %s)",
             extra_stations.size() + (show_custom_effective ? 1u : 0u), separate_stations ? "on" : "off");
}

void Runtime::resolve_game_audio_natives()
{
    native_track_duration = 0;
    native_track_remaining = 0;
    native_music_only = 0;
    native_track_sound = 0;
    native_skip_forward = 0;
    native_door_angle = native_door_has = native_door_broken = 0;
    native_entity_exists = native_entity_coords = 0;
    if (!block.resolve) return;
    auto resolve = [this](const char* name) -> std::uint64_t {
        const std::uint64_t hash = block.resolve(block.context, name, std::strlen(name));
        return hash == 0 || hash == UINT64_MAX ? 0ull : hash;
    };
    native_track_duration = resolve("AUDIO::_GET_CURRENT_TRACK_DURATION");
    native_track_remaining = resolve("AUDIO::_GET_CURRENT_TRACK_TIME_REMAINING");
    native_music_only = resolve("AUDIO::_SET_RADIO_STATION_MUSIC_ONLY");
    native_track_sound = resolve("AUDIO::GET_CURRENT_TRACK_SOUND_NAME");
    native_skip_forward = resolve("AUDIO::_SKIP_RADIO_STATION_FORWARD");
    native_door_angle = resolve("VEHICLE::GET_VEHICLE_DOOR_ANGLE_RATIO");
    native_door_has = resolve("VEHICLE::_DOES_VEHICLE_HAVE_DOOR");
    native_door_broken = resolve("VEHICLE::_IS_VEHICLE_DOOR_BROKEN");
    native_entity_exists = resolve("ENTITY::DOES_ENTITY_EXIST");
    native_entity_coords = resolve("ENTITY::GET_ENTITY_COORDS");
}

float Runtime::native_track_seconds(std::uint64_t hash, std::uint32_t station) const
{
    if (!hash || !block.native) return 0.0f;
    const std::uint64_t args[1] = {station};
    std::uint64_t extra[4]{};
    const std::uint64_t bits = block.native(block.context, hash, args, 1, extra);
    if (bits == UINT64_MAX) return 0.0f;
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof value);
    return std::isfinite(value) && value > 0.0f ? value : 0.0f;
}

void Runtime::set_vehicle(const RadioSource* source)
{
    vehicle = {};
    if (!source) return;
    vehicle.valid = source->valid != 0;
    vehicle.kind = source->kind;
    vehicle.lo = source->entity_lo;
    vehicle.hi = source->entity_hi;
    vehicle.seated = source->valid != 0 && source->kind == 0 && source->no_radio_vehicle == 0 &&
                     (source->entity_lo | source->entity_hi) != 0;
}

bool Runtime::spotify_source_active() const
{
    const int index = g_engine.station_index();
    return index >= 0 && index < static_cast<int>(slot_kinds.size()) &&
           slot_kinds[index] == SlotKind::spotify && !slot_removed[index] && !g_engine.station_off(index);
}

int Runtime::spotify_slot() const
{
    const int count = static_cast<int>(std::min<size_t>(g_engine.station_count(), slot_kinds.size()));
    for (int i = 0; i < count; ++i) {
        if (slot_kinds[i] == SlotKind::spotify && !slot_removed[i] && slot_wanted(i)) return i;
    }
    return -1;
}

bool Runtime::parked_car_in_range(float lx, float ly, float lz, float& gain)
{
    if (!(parked_car_lo | parked_car_hi) || !native_entity_exists || !native_entity_coords || !block.native)
        return false;
    const std::uint64_t entity[2] = {parked_car_lo, parked_car_hi};
    std::uint64_t extra[4]{};
    const std::uint64_t exists = block.native(block.context, native_entity_exists, entity, 2, extra);
    if (exists == UINT64_MAX || (exists & 0xffu) == 0) return false;
    const std::uint64_t args[3] = {parked_car_lo, parked_car_hi, 1};
    std::fill_n(extra, 4, 0);
    const std::uint64_t value = block.native(block.context, native_entity_coords, args, 3, extra);
    if (value == UINT64_MAX) return false;
    const std::uint32_t xb = static_cast<std::uint32_t>(value);
    const std::uint32_t yb = static_cast<std::uint32_t>(value >> 32);
    const std::uint32_t zb = static_cast<std::uint32_t>(extra[1]);
    float x = 0.0f, y = 0.0f, z = 0.0f;
    std::memcpy(&x, &xb, 4);
    std::memcpy(&y, &yb, 4);
    std::memcpy(&z, &zb, 4);
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    const float dx = x - lx, dy = y - ly, dz = z - lz;
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float range = std::clamp(g_cfg.outside_range, 5.0f, 100.0f);
    if (distance >= range) return false;
    parked_x = x;
    parked_y = y;
    parked_z = z;
    gain = fm::parked_spotify_gain(distance, range, g_cfg.outside_volume, false);
    return true;
}

float Runtime::cabin_door_factor()
{
    if (g_cfg.spotify_door_muffle <= 0 || !(parked_car_lo | parked_car_hi) || !block.native) return 1.0f;
    const uint64_t now = platform::ticks();
    if (door_checked && now - door_checked < 100) return door_factor;
    door_checked = now;
    if (!native_door_angle || !native_door_has) {
        door_factor = 1.0f;
        return door_factor;
    }
    auto call = [this](std::uint64_t hash, const std::uint64_t* args, size_t count) -> std::uint64_t {
        std::uint64_t extra[4]{};
        return block.native(block.context, hash, args, count, extra);
    };
    float widest = -1.0f;
    for (std::uint64_t door = 0; door < 4; ++door) {
        const std::uint64_t args[3] = {parked_car_lo, parked_car_hi, door};
        const std::uint64_t has = call(native_door_has, args, 3);
        if (has == UINT64_MAX || (has & 0xffu) == 0) continue;
        if (native_door_broken) {
            const std::uint64_t broken = call(native_door_broken, args, 3);
            if (broken != UINT64_MAX && (broken & 0xffu) != 0) {
                widest = 1.0f;
                continue;
            }
        }
        const std::uint64_t bits = call(native_door_angle, args, 3);
        if (bits == UINT64_MAX) continue;
        const std::uint32_t low = static_cast<std::uint32_t>(bits);
        float angle = 0.0f;
        std::memcpy(&angle, &low, sizeof angle);
        if (std::isfinite(angle)) widest = std::max(widest, std::clamp(angle, 0.0f, 1.0f));
    }
    if (widest < 0.0f) {
        door_factor = 1.0f;
    } else {
        const float strength = static_cast<float>(std::clamp(g_cfg.spotify_door_muffle, 0, 80)) / 100.0f;
        door_factor = 1.0f - (1.0f - widest) * strength;
    }
    return door_factor;
}

void Runtime::setup_ad_break()
{
    fm::AdBreakActions actions;
    actions.tuned = [this] { return ad_tuned; };
    actions.item = [this] { return custom_track_sound(); };
    actions.length = [this] { return native_track_seconds(native_track_duration, ad_hash); };
    actions.left = [this] { return native_track_left(ad_hash); };
    actions.skip = [this](float seconds) { return skip_radio_forward(seconds); };
    actions.songs_only = [this](bool on) { set_music_only(on); };
    actions.hold = [this](bool on) { g_engine.set_ad_hold(on); };
    actions.heard = [this] { return game_audio_custom_heard(60); };
    actions.log = [this](const std::string& line) { log_line("%s", line.c_str()); };
    ad_break.set_actions(std::move(actions));
}

void Runtime::cancel_ad_break()
{
    if (!ad_break.active()) return;
    const bool on_air = ad_break.state() == fm::AdBreak::State::on_air;
    const float left = on_air ? native_track_left(ad_hash) : 0.0f;
    ad_break.cancel();
    ad_station = -1;
    if (on_air && left > 0.0f && skip_radio_forward(left + 0.2f))
        log_line("break: skipped the rest of the advert/news (%.1f s)", left);
    ad_hash = current_custom_hash;
}

void Runtime::set_music_only(bool on)
{
    if (!native_music_only || !block.native) return;
    music_only_last = platform::ticks();
    music_only_hash = ad_hash;
    const std::uint64_t args[2] = {ad_hash, on ? 1ull : 0ull};
    std::uint64_t extra[4]{};
    block.native(block.context, native_music_only, args, 2, extra);
}

std::uint32_t Runtime::custom_track_sound()
{
    if (!native_track_sound || !block.native) return 0;
    const std::uint64_t args[1] = {ad_hash};
    std::uint64_t extra[4]{};
    const std::uint64_t value = block.native(block.context, native_track_sound, args, 1, extra);
    return value == UINT64_MAX ? 0u : static_cast<std::uint32_t>(value);
}

bool Runtime::skip_radio_forward(float seconds)
{
    if (!native_skip_forward || !block.native) return false;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &seconds, sizeof bits);
    const std::uint64_t args[2] = {ad_hash, bits};
    std::uint64_t extra[4]{};
    const std::uint64_t value = block.native(block.context, native_skip_forward, args, 2, extra);
    return value != UINT64_MAX && (value & 0xffu) != 0;
}

float Runtime::native_track_left(std::uint32_t station) const
{
    if (!native_track_remaining || !block.native) return 0.0f;
    const std::uint64_t args[1] = {station};
    std::uint64_t extra[4]{};
    const std::uint64_t bits = block.native(block.context, native_track_remaining, args, 1, extra);
    if (bits == UINT64_MAX) return 0.0f;
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof value);
    return std::isfinite(value) ? value : 0.0f;
}

void Runtime::install_game_audio()
{
    if (ad_break.active()) ad_break.cancel();
    g_engine.set_ad_hold(false);
    if (parked_ring_active) {
        g_engine.set_parked_speaker(false);
        game_feed_end_parked(false);
        parked_ring_active = false;
        parked_ring_failed = false;
    }
    track_lengths_last = custom_left_last = 0;
    last_custom_len = -1.0f;
    station_lengths_synced = false;
    station_lengths.fill(0.0f);
    const bool wanted = g_cfg.wheel_mode && g_cfg.game_sound;
    if (!wanted) {
        if (game_audio_installed()) game_audio_uninstall();
        game_feed_active = false;
        g_engine.set_game_feed(false);
        return;
    }
    if (!native_track_duration || !native_track_remaining) {
        log_line("Custom Radio: game-sound unavailable: title track-length natives not resolved; using own player");
        if (game_audio_installed()) game_audio_uninstall();
        game_feed_active = false;
        g_engine.set_game_feed(false);
        return;
    }
    const bool installed = game_audio_install(
        &log_line, platform::path_text(data / "custom-index.lsix"), block.base);
    game_feed_active = installed;
    if (installed) {
        game_feed_set_boost_db(g_cfg.music_boost);
        game_audio_set_long_show(g_cfg.long_show ? 0x914C61B6u : 0);
    }
    g_engine.set_game_feed(game_feed_active);
}

void Runtime::init(std::string config_error)
{
    if (!config_error.empty()) { log_line("%s", config_error.c_str()); return; }
    create_if_missing(data / "state.ini", "");
    load_state();
    g_cfg = load_config(data / "radio.ini");
    g_logging_enabled.store(g_cfg.logging, std::memory_order_release);
    station_name = g_cfg.station_name;
    custom_logo = g_cfg.custom_logo;
    custom_logo_base = g_cfg.custom_logo;
    active_station = station_name;
    copy_text(playback.station, station_name);
    copy_text(playback.active_station, active_station);
    copy_text(playback.custom_logo, custom_logo);
    copy_text(playback.custom_logo_base, custom_logo_base);
    station_name_synced = true;
    active_station_synced = true;
    custom_logo_synced = true;
    custom_logo_base_synced = true;
    build_sources();
    artwork.set_covers_dir(platform::path_text(data / "cache" / "covers"));
    artwork.start(&log_line);
    lyrics.start(&log_line, platform::path_text(data));
    resolve_game_audio_natives();
    setup_ad_break();
    install_game_audio();
    construct_menu();
}

void Runtime::construct_menu()
{
    menu_options.root = data;
    menu_options.data_root = data;
    menu_options.links_root = data;
    menu_options.music_root = data;
    menu_options.paste = clipboard_text;
    menu_options.paste_unavailable = [] { return g_clipboard_unavailable.load(std::memory_order_relaxed); };
    menu_options.config_hooks.applied = [this](const menu::Field& field) { apply(field); };
    menu_options.config_hooks.game_volume = [this](int value) { controls.set_game_volume(value); };
    menu_options.source_hooks.can_add_source = [this] { return can_add(); };
    menu_options.source_hooks.links_changed = [this] { reconcile_youtube(); };
    menu_options.source_hooks.link_status = [this](const std::string& url) {
        if (!g_cfg.youtube) return std::string("Disabled");
        const auto found = youtube_status.find(native::youtube_key(url));
        return found != youtube_status.end() ? found->second : std::string("Checking");
    };
    menu_options.source_hooks.retry_link = [this](const fm::Station& station) {
        if (!g_cfg.youtube) return std::string("Turn on YouTube / SoundCloud in Sources first.");
        queue_youtube(station, true);
        return std::string("Checking the link again.");
    };
    menu_options.source_hooks.open_music_folder = [](const std::filesystem::path& folder) {
        return open_folder(folder);
    };
    menu_options.audio = [this] {
        return !game_audio_installed() ? menu::AudioPath::fallback : game_feed_active ? menu::AudioPath::game : menu::AudioPath::compatibility;
    };
    menu_options.xbox_prompts = [this] { return xbox_prompts.load(std::memory_order_acquire); };
    menu_options.stations = [this] { return list_station_menu(); };
    menu_options.station_groups = [this] { return list_station_groups(); };
    menu_options.station_set = [this](const std::string& id, const std::string& key, const std::string& value) {
        return set_station_menu(id, key, value);
    };
    menu_options.stations_folder = [this] { return open_folder(data / "stations"); };
    menu = std::make_unique<MenuHost>(std::move(menu_options));
    controls = fm::input::ControlRouter(&menu->config());
    controls.set_game_volume(g_cfg.game_radio_volume);
    menu_open = false;
}

void Runtime::apply(const menu::Field& field)
{
    if (field.key == "spotify_player" || field.key == "spotify_launch") spotify_set_preferences(g_cfg.spotify_player, g_cfg.spotify_launch);
    if (field.key == "apple_music_player") spotify_set_apple_preferences(g_cfg.apple_music_player, g_cfg.apple_music_launch);
    if (field.key == "tidal_launch") spotify_set_tidal_launch(g_cfg.tidal_launch);
    if (field.key == "spotify_boost") spotcap_set_boost_db(g_cfg.spotify_boost);
    if (field.key == "apple_music_boost") spotcap_set_apple_boost_db(g_cfg.apple_music_boost);
    if (field.key == "music_boost") game_feed_set_boost_db(g_cfg.music_boost);
    if (field.key == "youtube_cache_mb") yt_set_cache_limit(g_cfg.yt_cache_mb);
    if (field.key == "youtube_preload") yt_set_preload(g_cfg.yt_preload, g_cfg.yt_preload_songs, g_cfg.yt_preload_mb);
    if (field.key == "game_sound") {
        if (!g_cfg.game_sound) {
            game_audio_uninstall();
            game_feed_active = false;
            g_engine.set_game_feed(false);
        } else {
            install_game_audio();
        }
    }
    if (field.key == "local_music" || field.key == "youtube" || field.key == "spotify" ||
        field.key == "apple_music" || field.key == "tidal" || field.key == "plex" ||
        field.key == "subsonic" || field.key == "hide_uninstalled") sync_sources();
    if (field.key == "remember_position" && g_cfg.remember_position) remember_position(true);
    if (field.key == "show_custom" || field.key == "separate_stations" || field.key == "double_tap_station" ||
        field.key == "double_tap_custom") {
        if (field.key == "separate_stations" && g_cfg.separate_stations != separate_stations)
            log_line("Custom Radio: changing Multiple stations takes effect after a restart");
        show_custom_effective = g_cfg.show_custom || extra_stations.empty();
        sync_extra_stations();
    }
    if (field.key == "logging") {
        g_logging_enabled.store(g_cfg.logging, std::memory_order_release);
        if (g_cfg.logging) log_line("custom-radio: debug logging enabled");
    }
}

void Runtime::take_input(const input::Frame& frame, uint32_t flags)
{
    check_youtube_txt();
    if (!menu) return;
    const auto tick = menu->begin_tick(frame.now_ms);
    menu->feed(tick, frame);
    const bool was_menu_open = menu_open;
    menu_open = menu->snapshot(tick).active;
    input::Context context;
    context.focused = (flags & SR_FOCUSED) != 0;
    context.game_paused = paused.load(std::memory_order_acquire) || (flags & SR_PAUSED) != 0;
    context.playback = (flags & SR_WHEEL) ? input::PlaybackContext::wheel : input::PlaybackContext::anytime;
    context.custom_selected = (flags & SR_SELECTED) != 0;
    context.custom_active = (flags & SR_POWERED) != 0;
    context.settings_open = was_menu_open || menu_open;
    if (separate_stations) {
        context.change_source = [](void* self, bool next) {
            return static_cast<Runtime*>(self)->change_station_source(next);
        };
        context.source_context = this;
    }
    const bool y_down = (frame.pad & XI_Y) != 0;
    const bool y_rise = y_down && (last_pad & XI_Y) == 0;
    last_pad = frame.pad;
    if (y_rise && context.focused && !context.game_paused && !context.settings_open)
        y_tap_pending = true;
    const auto effects = controls.tick(frame, context);
    if (effects.toggle_custom) last_custom = !last_custom;
    if (effects.pause_changed) controls.set_user_paused(effects.paused);
    if (effects.source_changed) {
        if (ad_break.active()) log_line("break: dropped (source changed)");
        cancel_ad_break();
        remember(g_engine.station_index(), true);
    }
    if (effects.track_changed) {
        skip_pending.store(true);
        skip_request_ms = platform::ticks();
        log_line("custom-radio: track change requested");
    }
    if (effects.game_volume_changed) {
        controls.flush_volume(platform::ticks(), true);
    }
    if (was_menu_open || menu_open) refresh_menu();
    if (effects.volume_changed || effects.game_volume_changed || effects.source_changed) save_state();
}

void Runtime::queue_youtube(const fm::Station& station, bool retry)
{
    if (!g_cfg.youtube) return;
    const auto key = native::youtube_key(station.url);
    if (youtube_ticket.count(key)) return;
    if (!yt_started()) {
        youtube_started = true;
        yt_start(&log_line, {platform::path_text(data), g_cfg.yt_auto_download, g_cfg.yt_auto_update, g_cfg.yt_cache_mb}, {}, [](int, std::vector<YtTrack>) {});
    }
    youtube_ticket[key] = ++next_ticket;
    youtube_status[key] = "Checking";
    const std::string alias = platform::narrow(station.name);
    yt_add(station.url, [this, key, url = station.url, alias](auto list, std::string name) {
        if (!alias.empty()) name = alias;
        std::lock_guard lock(pending_mutex);
        pending.push_back({List::youtube, -1, std::move(name), opaque_id("yt:", key), key, url, std::move(list)});
    }, retry);
}

void Runtime::reconcile_youtube()
{
    bool loaded = false;
    const auto links = links_sources().load_links(&loaded);
    if (!loaded) return; // a temporary sharing failure is not an empty list
    std::vector<std::string> wanted;
    for (const auto& station : links) wanted.push_back(native::youtube_key(station.url));
    for (size_t i = 0; i < known_youtube.size();) {
        if (std::find(wanted.begin(), wanted.end(), known_youtube[i]) != wanted.end()) { ++i; continue; }
        const auto key = std::move(known_youtube[i]);
        known_youtube.erase(known_youtube.begin() + i);
        youtube_ticket.erase(key);
        youtube_status.erase(key);
        const auto id = opaque_id("yt:", key);
        const auto found = std::find(ids.begin(), ids.end(), id);
        if (found != ids.end()) {
            const int index = static_cast<int>(std::distance(ids.begin(), found));
            if (manual_youtube_slots.count(index)) continue;   // a station.ini source=youtube station keeps its own source
            slot_removed[index] = true;
            g_engine.set_station_off(index, true);
            log_line("youtube: '%s' was taken out of youtube.txt, so it's off Custom",
                     platform::narrow(g_engine.station_name(index)).c_str());
        }
    }
    for (const auto& station : links) {
        const auto key = native::youtube_key(station.url);
        if (std::find(known_youtube.begin(), known_youtube.end(), key) == known_youtube.end())
            known_youtube.push_back(key);
        const auto id = opaque_id("yt:", key);
        if (auto found = std::find(ids.begin(), ids.end(), id); found != ids.end()) {
            const int index = static_cast<int>(std::distance(ids.begin(), found));
            slot_removed[index] = false;
            g_engine.set_station_off(index, !g_cfg.youtube);
            const std::string old_name = platform::narrow(g_engine.station_name(index));
            const std::string new_name = platform::narrow(station.name);
            if (!new_name.empty() && new_name != old_name &&
                g_engine.set_station_name(index, station.name)) {
                source_name_dirty = true;
                // An auto station folder follows the link's name unless you renamed it yourself
                // in the Stations tab; a differently named station keeps its own name.
                bool changed = false;
                auto follow = [&](const std::string& dir, std::string& current) {
                    if (dir.empty() || current != old_name || current == new_name) return;
                    if (!fm::stations::write_key(std::filesystem::path(dir) / "station.ini", "name", new_name))
                        return;
                    current = new_name;
                    changed = true;
                };
                for (auto& extra : extra_stations) {
                    if (!extra.is_group) follow(extra.dir, extra.name);
                    else for (auto& member : extra.members) follow(member.dir, member.name);
                }
                if (changed) sync_extra_stations();
            }
            const auto tit = tracks.find(index);
            if (tit != tracks.end() && !tit->second.empty()) {
                youtube_status[key] = "Ready";
            } else if (!g_cfg.youtube) {
                youtube_status[key] = "Disabled";
            } else if (!youtube_ticket.count(key)) {
                queue_youtube(station, true);
            }
            continue;
        }
        if (!g_cfg.youtube) {
            youtube_status[key] = "Disabled";
            continue;
        }
        if (can_add()) queue_youtube(station);
        else youtube_status[key] = "No free slot";
    }
    youtube_txt_mtime = file_mtime(data / "youtube.txt");
}

void Runtime::check_youtube_txt()
{
    const uint64_t now = platform::ticks();
    if (now < last_youtube_check) return;
    last_youtube_check = now + 1000;
    const uint64_t mtime = file_mtime(data / "youtube.txt");
    if (!mtime || mtime == youtube_txt_mtime) return;
    reconcile_youtube();
}

void Runtime::refresh_menu()
{
    if (!menu) return;
    auto own = menu->snapshot(menu->begin_tick(platform::ticks()));
    std::lock_guard lock(menu_mutex);
    ++menu_revision;
    menu_snapshot = std::move(own);
}

// Adapter wrappers
extern "C" void* full_runtime_create(const char* data_dir, const sr_output* output,
                          const platform::AudioOps* audio, const NativeBlock* native,
                          char* error, uint32_t error_size, uint32_t wheel_room_param)
{
    if (!data_dir || !output || !audio || !native) return nullptr;
    try {
        std::filesystem::create_directories(data_dir);
        std::string configuration_error;
        if (!ensure_config_file(std::filesystem::path(data_dir) / "radio.ini", configuration_error)) {
            if (error && error_size) std::snprintf(error, error_size, "%s", configuration_error.c_str());
            return nullptr;
        }
        const std::filesystem::path root(data_dir);
        migrate_music_folder(root, module_folder());
        std::error_code ec;
        if (!std::filesystem::exists(root / "music", ec))
            std::filesystem::create_directories(root / "music", ec);
        auto runtime = std::make_unique<Runtime>(root, *output, *audio, *native);
        runtime->wheel_room = static_cast<uint32_t>(std::clamp<int>(
            static_cast<int>(wheel_room_param), 0, 89));
        platform::install_audio_ops(&runtime->audio);
        runtime->init({});
        return runtime.release();
    } catch (const std::exception& exception) {
        if (error && error_size) std::snprintf(error, error_size, "%s", exception.what());
        return nullptr;
    }
}
extern "C" void full_runtime_destroy(void* pointer) { delete static_cast<Runtime*>(pointer); }
extern "C" void full_runtime_frame(void* pointer, const sr_state* state)
{
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime || !state) return;
    runtime->publish(*state);
    flush_logs(runtime->block);
}
extern "C" void full_runtime_vehicle(void* pointer, const RadioSource* source)
{
    auto* runtime = static_cast<Runtime*>(pointer);
    if (runtime && source) runtime->set_vehicle(source);
}
extern "C" void full_runtime_set_controller(void* pointer, void* controller)
{
    auto* runtime = static_cast<Runtime*>(pointer);
    if (runtime) runtime->attach_controller(controller);
}
extern "C" void full_runtime_pause(void* pointer, bool paused)
{
    if (pointer) static_cast<Runtime*>(pointer)->paused.store(paused, std::memory_order_release);
}
extern "C" int32_t full_runtime_command(void* pointer, uint32_t command)
{
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime) return -1;
    switch (command) {
        case SR_NEXT:
            runtime->skip_pending.store(true);
            runtime->skip_request_ms = platform::ticks();
            log_line("custom-radio: next track command");
            g_engine.next_track();
            return 0;
        case SR_PREVIOUS:
            runtime->skip_pending.store(true);
            runtime->skip_request_ms = platform::ticks();
            log_line("custom-radio: previous track command");
            g_engine.prev_track();
            return 0;
        case SR_TOGGLE: runtime->controls.set_user_paused(!runtime->controls.user_paused()); return 0;
        case SR_SHUFFLE: {
            const auto* field = menu::field("shuffle");
            if (!field) return -1;
            const auto before = g_cfg.shuffle ? "1" : "0";
            const auto failure = runtime->menu->config().save_option(*field, before, g_cfg.shuffle ? "0" : "1");
            if (!failure.empty()) { log_line("%s", failure.c_str()); return -1; }
            return 0;
        }
        default: return -1;
    }
}
extern "C" int32_t full_runtime_info(void* pointer, sr_info* info)
{
    if (!info) return -1;
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime) return -1;
    {
        std::lock_guard lock(runtime->info_mutex);
        *info = runtime->info;
    }
    info->playing = runtime->last_powered ? 1u : 0u;
    return 0;
}
extern "C" int32_t full_runtime_playback(void* pointer, PlaybackInfo* playback)
{
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime || !playback) return -1;
    std::lock_guard lock(runtime->info_mutex);
    *playback = runtime->playback;
    return 0;
}
extern "C" size_t full_runtime_artwork(void* pointer, uint64_t revision, unsigned char* bytes, size_t capacity)
{
    if (!pointer || revision == 0) return 0;
    auto* runtime = static_cast<Runtime*>(pointer);
    std::lock_guard lock(runtime->info_mutex);
    if (!runtime->cover || revision != runtime->info.artwork_revision) return 0;
    const std::vector<std::uint8_t>* payload = &runtime->cover->encoded;
    if (payload->empty()) {
        if (runtime->cover_png_revision != revision) {
            runtime->cover_png = encode_cover_png(*runtime->cover);
            runtime->cover_png_revision = revision;
        }
        payload = &runtime->cover_png;
    }
    if (payload->empty() || payload->size() > 4 * 1024 * 1024) return 0;
    if (!bytes && capacity == 0) return payload->size();
    if (!bytes) return 0;
    const size_t amount = std::min(capacity, payload->size());
    if (amount) std::memcpy(bytes, payload->data(), amount);
    return amount;
}
extern "C" size_t full_runtime_artwork_rgba(void* pointer, uint64_t revision, unsigned char* bytes,
                                            size_t capacity, uint32_t* width, uint32_t* height)
{
    if (width) *width = 0;
    if (height) *height = 0;
    if (!pointer || revision == 0) return 0;
    auto* runtime = static_cast<Runtime*>(pointer);
    std::lock_guard lock(runtime->info_mutex);
    if (!runtime->cover || revision != runtime->info.artwork_revision) return 0;
    const auto& cover = *runtime->cover;
    if (cover.w <= 0 || cover.h <= 0) return 0;
    const size_t expected = static_cast<size_t>(cover.w) * static_cast<size_t>(cover.h) * 4u;
    if (cover.rgba.size() != expected || expected > 4 * 1024 * 1024) return 0;
    if (width) *width = static_cast<uint32_t>(cover.w);
    if (height) *height = static_cast<uint32_t>(cover.h);
    if (!bytes && capacity == 0) return expected;
    if (!bytes) return 0;
    const size_t amount = std::min(capacity, expected);
    if (amount) std::memcpy(bytes, cover.rgba.data(), amount);
    return amount;
}
extern "C" const char* full_runtime_station_name(void* pointer)
{
    if (!pointer) return "Custom";
    return static_cast<Runtime*>(pointer)->station_name.c_str();
}
extern "C" void full_runtime_input(void* pointer, const InputPacket& packet, uint32_t flags)
{
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime) return;
    input::Frame frame;
    std::copy_n(packet.keys, std::size(packet.keys), frame.keys.begin());
    frame.pad = packet.pad;
    frame.left_trigger = packet.left_trigger;
    frame.right_trigger = packet.right_trigger;
    frame.now_ms = packet.now_ms;
    if (packet.text && packet.text_len) frame.text.assign(packet.text, std::min<size_t>(packet.text_len, 4096));
    runtime->xbox_prompts.store(packet.vendor != 2, std::memory_order_release);
    runtime->take_input(frame, flags);
}
extern "C" MenuHeader full_runtime_menu_header(void* pointer)
{
    MenuHeader answer{};
    if (!pointer) return answer;
    auto* runtime = static_cast<Runtime*>(pointer);
    std::lock_guard lock(runtime->menu_mutex);
    answer.revision = runtime->menu_revision;
    answer.tab = runtime->menu_snapshot.tab;
    answer.row_count = runtime->menu_snapshot.rows.size();
    answer.active = runtime->menu_snapshot.active;
    answer.typing = runtime->menu_snapshot.typing;
    return answer;
}
extern "C" size_t full_runtime_menu_rows(void* pointer, MenuRow* out, size_t capacity)
{
    if (!pointer || !out) return 0;
    auto* runtime = static_cast<Runtime*>(pointer);
    std::lock_guard lock(runtime->menu_mutex);
    const size_t count = std::min(capacity, runtime->menu_snapshot.rows.size());
    for (size_t i = 0; i < count; ++i) {
        const auto& in = runtime->menu_snapshot.rows[i];
        out[i] = MenuRow{};
        out[i].kind = static_cast<unsigned>(in.kind);
        out[i].maximum = in.maximum;
        out[i].minimum = in.minimum;
        out[i].step = in.step;
        out[i].flags = in.flags;
        out[i].token = in.token;
        out[i].index = in.pane_index;
        out[i].enabled = in.enabled;
        out[i].current = in.current;
        copy_text(out[i].section, in.section);
        copy_text(out[i].label, in.label);
        copy_text(out[i].value, in.value);
        copy_text(out[i].help, in.help);
    }
    return count;
}
extern "C" void full_runtime_menu_open(void* pointer, bool active)
{
    if (!pointer) return;
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime->menu) return;
    if (active && !runtime->menu_open) runtime->menu->open(runtime->menu->begin_tick(platform::ticks()));
    else if (!active && runtime->menu_open) runtime->menu->close(runtime->menu->begin_tick(platform::ticks()));
    runtime->menu_open = active;
    runtime->refresh_menu();
}
extern "C" void full_runtime_menu_tab(void* pointer, int tab)
{
    if (!pointer || tab < 0) return;
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime->menu || !runtime->menu_open) return;
    runtime->menu->tab(runtime->menu->begin_tick(platform::ticks()), static_cast<unsigned>(tab));
    runtime->refresh_menu();
}
extern "C" void full_runtime_menu_focus(void* pointer, unsigned pane_index)
{
    if (!pointer) return;
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime->menu || !runtime->menu_open) return;
    runtime->menu->focus(runtime->menu->begin_tick(platform::ticks()), pane_index);
    runtime->refresh_menu();
}
extern "C" void full_runtime_menu_row_action(void* pointer, unsigned row, int value, uint32_t token, int command)
{
    if (!pointer) return;
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime->menu) return;
    auto tick = runtime->menu->begin_tick(platform::ticks());
    if (command) runtime->menu->command(tick, static_cast<unsigned>(command), row, token);
    else runtime->menu->apply(tick, row, value, token);
    runtime->refresh_menu();
}
extern "C" void full_runtime_seek(void* pointer, int delta_ms)
{
    if (!pointer || delta_ms == 0) return;
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime->engine_ready) return;
    g_engine.seek_by(delta_ms);
}
extern "C" size_t full_runtime_tracks(void* pointer, TrackRow* out, size_t capacity, TrackListHeader* header)
{
    TrackListHeader hdr{};
    hdr.station = -1;
    hdr.current_index = -1;
    if (!pointer) {
        if (header) *header = hdr;
        return 0;
    }
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime->engine_ready) {
        if (header) *header = hdr;
        return 0;
    }
    const bool want_rows = out != nullptr && capacity > 0;
    const auto snap = g_engine.track_list(want_rows);
    hdr.station = snap.station;
    hdr.current_index = snap.current_index;
    hdr.total = snap.total;
    hdr.flags = (snap.media_app ? 1u : 0u) | (snap.stream ? 2u : 0u) | (snap.loading ? 4u : 0u);
    if (header) *header = hdr;
    if (!want_rows) return 0;
    const size_t count = std::min(capacity, snap.tracks.size());
    for (size_t i = 0; i < count; ++i) {
        out[i] = TrackRow{};
        out[i].index = snap.tracks[i].index;
        out[i].duration = static_cast<float>(snap.tracks[i].duration);
        copy_text(out[i].title, snap.tracks[i].title);
        copy_text(out[i].artist, snap.tracks[i].artist);
    }
    return count;
}
extern "C" int32_t full_runtime_jump_track(void* pointer, int32_t station, int32_t index)
{
    if (!pointer || index < 0) return -1;
    auto* runtime = static_cast<Runtime*>(pointer);
    if (!runtime->engine_ready) return -1;
    runtime->skip_pending.store(true);
    runtime->skip_request_ms = platform::ticks();
    return g_engine.jump_to_track(station, index) ? 0 : -1;
}

} // namespace native
} // namespace fm
