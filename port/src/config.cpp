#include "config.hpp"

#include "audio_dsp.hpp"
#include "radio_engine.hpp"
#include "level.hpp"
#include "spotify.hpp"
#include "spotify_capture.hpp"
#include "youtube.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace fm {
std::atomic<bool> g_logging_enabled{false};
namespace {
std::string upper_copy(std::string value)
{
    for (char& c : value) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return value;
}

template<class T>
T bounded_setting(const char* name, const std::string& text, T fallback)
{
    const auto* spec = menu::field(name);
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (!spec || end == text.c_str() || !std::isfinite(value)) return fallback;
    return static_cast<T>(std::clamp(value, spec->low, spec->high));
}

bool parse_binding(Config& c, const std::string& k, const std::string& v)
{
    if (k == "KEY_TOGGLE") { c.key_toggle = parse_key(v); return true; }
    if (k == "KEY_NEXT" || k == "KEY_NEXT_SOURCE") { c.key_next = parse_key(v); return true; }
    if (k == "KEY_PREV" || k == "KEY_PREV_SOURCE") { c.key_prev = parse_key(v); return true; }
    if (k == "KEY_PAUSE") { c.key_pause = parse_key(v); return true; }
    if (k == "KEY_NEXT_TRACK" || k == "KEY_SKIP") { c.key_next_track = parse_key(v); return true; }
    if (k == "KEY_PREV_TRACK") { c.key_prev_track = parse_key(v); return true; }
    if (k == "KEY_VOL_UP") { c.key_vol_up = parse_key(v); return true; }
    if (k == "KEY_VOL_DOWN") { c.key_vol_down = parse_key(v); return true; }
    if (k == "PAD_TOGGLE") { c.pad_toggle = parse_pad(v); return true; }
    if (k == "PAD_NEXT" || k == "PAD_NEXT_SOURCE") { c.pad_next = parse_pad(v); return true; }
    if (k == "PAD_PREV" || k == "PAD_PREV_SOURCE") { c.pad_prev = parse_pad(v); return true; }
    if (k == "PAD_WHEEL_SOURCE") { c.pad_wheel_source = parse_pad(v); return true; }
    if (k == "PAD_WHEEL_NEXT_TRACK") { c.pad_wheel_next_track = parse_pad(v); return true; }
    if (k == "PAD_WHEEL_PREV_TRACK") { c.pad_wheel_prev_track = parse_pad(v); return true; }
    if (k == "PAD_PAUSE") { c.pad_pause = parse_pad(v); return true; }
    if (k == "PAD_NEXT_TRACK" || k == "PAD_SKIP") { c.pad_next_track = parse_pad(v); return true; }
    if (k == "PAD_PREV_TRACK") { c.pad_prev_track = parse_pad(v); return true; }
    if (k == "PAD_VOL_UP") { c.pad_vol_up = parse_pad(v); return true; }
    if (k == "PAD_VOL_DOWN") { c.pad_vol_down = parse_pad(v); return true; }
    if (k == "PAD_SHUFFLE") { c.pad_shuffle = parse_pad(v); return true; }
    if (k == "PAD_REPEAT") { c.pad_repeat = parse_pad(v); return true; }
    if (k == "KEY_SCRUB_FWD") { c.key_scrub_fwd = parse_key(v); return true; }
    if (k == "KEY_SCRUB_BACK") { c.key_scrub_back = parse_key(v); return true; }
    if (k == "KEY_SHUFFLE") { c.key_shuffle = parse_key(v); return true; }
    if (k == "KEY_REPEAT") { c.key_repeat = parse_key(v); return true; }
    if (k == "PAD_WHEEL_VOL_UP") { c.pad_wheel_vol_up = parse_pad(v); return true; }
    if (k == "PAD_WHEEL_VOL_DOWN") { c.pad_wheel_vol_down = parse_pad(v); return true; }
    if (k == "PAD_WHEEL_PAUSE") { c.pad_wheel_pause = parse_pad(v); return true; }
    if (k == "PAD_WHEEL_HOLD_NEXT_SOURCE") { c.pad_wheel_hold_next_source = parse_pad(v); return true; }
    if (k == "PAD_WHEEL_HOLD_PREV_SOURCE") { c.pad_wheel_hold_prev_source = parse_pad(v); return true; }
    if (k == "PAD_WHEEL_HOLD_REPEAT") { c.pad_wheel_hold_repeat = parse_pad(v); return true; }
    return false;
}

std::uint32_t parse_color(std::string value)
{
    if (!value.empty() && value.front() == '#') value.erase(0, 1);
    auto color = static_cast<std::uint32_t>(std::strtoul(value.c_str(), nullptr, 16));
    return value.size() <= 6 ? (color << 8) | 0xff : color;
}

void apply_live_option(const menu::Field& field, const ConfigHooks& hooks)
{
    if (field.key == "volume") g_engine.change_volume(g_cfg.volume - g_engine.volume());
    if (field.key == "shuffle") g_engine.set_shuffle(g_cfg.shuffle);
    if (field.key == "repeat_count") g_engine.set_repeat_count(g_cfg.repeat_count);
    if (field.key == "radio_clock") g_engine.set_radio_clock(g_cfg.radio_clock);
    if (field.key == "game_radio_volume" && hooks.game_volume) hooks.game_volume(g_cfg.game_radio_volume);
    if (field.key == "level_songs" || field.key == "level_mode" || field.key == "level_target")
        level_configure({g_cfg.level_songs, g_cfg.level_target, g_cfg.level_album});
    if (field.key == "crossfade_ms") g_engine.set_crossfade_ms(g_cfg.crossfade_ms);
    if (field.key == "eq_preset") g_engine.set_eq_preset(g_cfg.eq_preset);
    if (field.key == "youtube_cache_mb") yt_set_cache_limit(g_cfg.yt_cache_mb);
    if (field.key == "youtube_cache_mb" || field.key.starts_with("youtube_preload"))
        yt_set_preload(g_cfg.yt_preload, g_cfg.yt_preload_songs, g_cfg.yt_preload_mb);
    if (field.key == "spotify_player" || field.key == "spotify_launch")
        spotify_set_preferences(g_cfg.spotify_player, g_cfg.spotify_launch);
    if (field.key == "apple_music_player" || field.key == "apple_music_launch")
        spotify_set_apple_preferences(g_cfg.apple_music_player, g_cfg.apple_music_launch);
    if (field.key == "tidal_launch") spotify_set_tidal_launch(g_cfg.tidal_launch);
    if (field.key == "spotify" || field.key == "apple_music" || field.key == "tidal")
        spotify_set_available(g_cfg.spotify, g_cfg.apple_music, g_cfg.tidal);
    if (field.key == "spotify_boost") spotcap_set_boost_db(g_cfg.spotify_boost);
    if (field.key == "apple_music_boost") spotcap_set_apple_boost_db(g_cfg.apple_music_boost);
    if (field.key == "logging") g_logging_enabled.store(g_cfg.logging, std::memory_order_release);
    if (hooks.applied) hooks.applied(field);
}
} // namespace

std::string trim_config(std::string value)
{
    const size_t a = value.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = value.find_last_not_of(" \t\r\n");
    value = value.substr(a, b - a + 1);
    if (const size_t comment = value.find(" ;"); comment != std::string::npos)
        value = trim_config(value.substr(0, comment));
    return value;
}

int parse_key(std::string value)
{
    value = upper_copy(trim_config(std::move(value)));
    if (value.empty()) return 0;
    if (value.starts_with("0X")) return static_cast<int>(std::strtol(value.c_str(), nullptr, 16));
    if (value.size() >= 2 && value.front() == 'F' && std::isdigit(static_cast<unsigned char>(value[1]))) {
        const int n = std::atoi(value.c_str() + 1);
        if (n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    return menu::key_code(value);
}

std::uint16_t parse_pad(std::string value)
{
    value = upper_copy(trim_config(std::move(value)));
    std::uint16_t bits = 0;
    size_t pos = 0;
    while (pos <= value.size()) {
        size_t end = value.find('+', pos);
        if (end == std::string::npos) end = value.size();
        const auto token = trim_config(value.substr(pos, end - pos));
        pos = end + 1;
        static const std::pair<const char*, std::uint16_t> names[] = {
            {"RB", XI_RIGHT_SHOULDER}, {"LB", XI_LEFT_SHOULDER},
            {"A", XI_A}, {"B", XI_B}, {"X", XI_X}, {"Y", XI_Y},
            {"UP", XI_DPAD_UP}, {"DOWN", XI_DPAD_DOWN}, {"LEFT", XI_DPAD_LEFT}, {"RIGHT", XI_DPAD_RIGHT},
            {"BACK", XI_BACK}, {"START", XI_START}, {"LS", XI_LEFT_THUMB}, {"RS", XI_RIGHT_THUMB},
            {"CROSS", XI_A}, {"CIRCLE", XI_B}, {"SQUARE", XI_X}, {"TRIANGLE", XI_Y},
            {"L1", XI_LEFT_SHOULDER}, {"R1", XI_RIGHT_SHOULDER}, {"CREATE", XI_BACK}, {"SHARE", XI_BACK},
            {"OPTIONS", XI_START}, {"L3", XI_LEFT_THUMB}, {"R3", XI_RIGHT_THUMB},
        };
        for (const auto& [name, bit] : names) if (token == name) bits |= bit;
    }
    return bits;
}

std::string pad_name(std::uint16_t buttons, bool xbox)
{
    struct Name { std::uint16_t bit; const char* ps; const char* xb; };
    static constexpr Name names[] = {
        {XI_LEFT_SHOULDER, "L1", "LB"}, {XI_RIGHT_SHOULDER, "R1", "RB"},
        {XI_BACK, "Create", "View"}, {XI_START, "Options", "Menu"},
        {XI_LEFT_THUMB, "L3", "LS"}, {XI_RIGHT_THUMB, "R3", "RS"},
        {XI_DPAD_UP, "D-pad Up", "D-pad Up"}, {XI_DPAD_DOWN, "D-pad Down", "D-pad Down"},
        {XI_DPAD_LEFT, "D-pad Left", "D-pad Left"}, {XI_DPAD_RIGHT, "D-pad Right", "D-pad Right"},
        {XI_A, "Cross", "A"}, {XI_B, "Circle", "B"}, {XI_X, "Square", "X"}, {XI_Y, "Triangle", "Y"},
    };
    std::string out;
    for (const auto& item : names) if (buttons & item.bit) {
        if (!out.empty()) out += " + ";
        out += xbox ? item.xb : item.ps;
    }
    return out;
}

std::string input_key_name(int vk)
{
    if (!vk) return "Off";
    if (auto name = menu::key_name(vk); !name.empty()) return name;
    char text[10];
    std::snprintf(text, sizeof text, "0x%02X", vk);
    return text;
}

Config parse_config(const std::string& text)
{
    Config c;
    const menu::ControlsPreset* preset = nullptr;
    bool first = true;
    for_each_config_line(text, [&](const std::string& raw) {
        const auto line = trim_config(first && raw.starts_with("\xef\xbb\xbf") ? raw.substr(3) : raw);
        first = false;
        if (line.empty() || line.front() == ';' || line.front() == '#') return;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) return;
        const auto key = upper_copy(trim_config(line.substr(0, eq)));
        const auto value = trim_config(line.substr(eq + 1));
        if (parse_binding(c, key, value)) return;
        if (key == "CONTROLS_PRESET") preset = menu::controls_preset(value);
        else if (key == "MODE") {
            c.radio_off_mode = upper_copy(value) == "RADIO_OFF";
            c.wheel_mode = upper_copy(value) == "WHEEL";
        }
        else if (key == "STATION_NAME") c.station_name = value;
        else if (key == "CUSTOM_TEXT") c.custom_text = std::atoi(value.c_str()) != 0;
        else if (key == "SILENCE_CLONE") c.silence_clone = std::atoi(value.c_str()) != 0;
        else if (key == "LONG_SHOW") c.long_show = std::atoi(value.c_str()) != 0;
        else if (key == "STATION_ICON") c.station_icon = std::atoi(value.c_str());
        else if (key == "CUSTOM_LOGO") c.custom_logo = value;
        else if (key == "MUTE_GAME_RADIO") c.mute_game_radio = std::atoi(value.c_str()) != 0;
        else if (key == "SHUFFLE") c.shuffle = std::atoi(value.c_str()) != 0;
        else if (key == "REMEMBER_POSITION") c.remember_position = std::atoi(value.c_str()) != 0;
        else if (key == "DOUBLE_TAP_CUSTOM") c.double_tap_custom = std::atoi(value.c_str()) != 0;
        else if (key == "REPEAT_COUNT") c.repeat_count = std::clamp(std::atoi(value.c_str()), 0, 99);
        else if (key == "RADIO_CLOCK") c.radio_clock = std::atoi(value.c_str()) != 0;
        else if (key == "VOLUME") c.volume = std::atoi(value.c_str());
        else if (key == "START_STATION") c.start_station = std::atoi(value.c_str());
        else if (key == "PAUSE_WHEN_UNFOCUSED") c.pause_unfocused = std::atoi(value.c_str()) != 0;
        else if (key == "SHOW_SONG") c.show_song = std::atoi(value.c_str()) != 0;
        else if (key == "SONG_LINES") c.song_lines = std::atoi(value.c_str()) != 0;
        else if (key == "WHEEL_TEXT")
            c.wheel_text = value.size() >= 2 && value.front() == '"' && value.back() == '"'
                ? value.substr(1, value.size() - 2) : value;
        else if (key == "SONG_MAX_CHARS") c.song_max_chars = bounded_setting("song_max_chars", value, c.song_max_chars);
        else if (key == "SPOTIFY") c.spotify = std::atoi(value.c_str()) != 0;
        else if (key == "SPOTIFY_PLAYER") {
            c.spotify_player = value;
            for (char& ch : c.spotify_player) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        else if (key == "SPOTIFY_LAUNCH") c.spotify_launch = std::atoi(value.c_str()) != 0;
        else if (key == "APPLE_MUSIC") c.apple_music = std::atoi(value.c_str()) != 0;
        else if (key == "APPLE_MUSIC_PLAYER") {
            c.apple_music_player = value;
            for (char& ch : c.apple_music_player) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        else if (key == "MUSIC_BOOST") c.music_boost = static_cast<float>(std::atof(value.c_str()));
        else if (key == "LEVEL_SONGS") c.level_songs = std::atoi(value.c_str()) != 0;
        else if (key == "LEVEL_TARGET") c.level_target = bounded_setting("level_target", value, c.level_target);
        else if (key == "LEVEL_MODE") c.level_album = upper_copy(value) == "ALBUM";
        else if (key == "CROSSFADE_MS") c.crossfade_ms = std::clamp(std::atoi(value.c_str()), 0, 8000);
        else if (key == "EQ_PRESET") c.eq_preset = parse_eq_preset(value);
        else if (key == "WORLD_GENRE") c.world_genre = value;
        else if (key == "WORLD_SHARE") c.world_share = std::atoi(value.c_str());
        else if (key == "CAR_SHARE") c.car_share = value.empty() ? -1 : std::atoi(value.c_str());
        else if (key == "PLACE_SHARE") c.place_share = value.empty() ? -1 : std::atoi(value.c_str());
        else if (key == "PLACE_MUSIC") c.place_music = std::atoi(value.c_str()) != 0;
        else if (key == "PLACE_KEEP") c.place_keep = value;
        else if (key == "SPOTIFY_BOOST") c.spotify_boost = static_cast<float>(std::atof(value.c_str()));
        else if (key == "APPLE_MUSIC_BOOST") c.apple_music_boost = static_cast<float>(std::atof(value.c_str()));
        else if (key == "APPLE_MUSIC_LAUNCH") c.apple_music_launch = std::atoi(value.c_str()) != 0;
        else if (key == "LOCAL_MUSIC") c.local_music = std::atoi(value.c_str()) != 0;
        else if (key == "SEPARATE_STATIONS") c.separate_stations = std::atoi(value.c_str()) != 0;
        else if (key == "SHOW_CUSTOM") c.show_custom = std::atoi(value.c_str()) != 0;
        else if (key == "STATION_LIMIT") c.station_limit = std::clamp(std::atoi(value.c_str()), 0, 89);
        else if (key == "DOUBLE_TAP_STATION") c.double_tap_station = trim_config(value);
        else if (key == "YOUTUBE") c.youtube = std::atoi(value.c_str()) != 0;
        else if (key == "PLEX") c.plex = std::atoi(value.c_str()) != 0;
        else if (key == "SUBSONIC") c.subsonic = std::atoi(value.c_str()) != 0;
        else if (key == "TIDAL") c.tidal = std::atoi(value.c_str()) != 0;
        else if (key == "TIDAL_LAUNCH") c.tidal_launch = std::atoi(value.c_str()) != 0;
        else if (key == "MEDIA_APP") c.media_app = std::atoi(value.c_str()) != 0;
        else if (key == "HIDE_UNINSTALLED") c.hide_uninstalled = std::atoi(value.c_str()) != 0;
        else if (key == "LOGGING") c.logging = std::atoi(value.c_str()) != 0;
        else if (key == "YOUTUBE_AUTO_DOWNLOAD") c.yt_auto_download = std::atoi(value.c_str()) != 0;
        else if (key == "YOUTUBE_AUTO_UPDATE") c.yt_auto_update = std::atoi(value.c_str()) != 0;
        else if (key == "YOUTUBE_CACHE_MB") c.yt_cache_mb = std::atoi(value.c_str());
        else if (key == "YOUTUBE_PRELOAD")
            c.yt_preload = upper_copy(value) == "SONGS" ? 1 : upper_copy(value) == "SIZE" ? 2 : 0;
        else if (key == "YOUTUBE_PRELOAD_SONGS") c.yt_preload_songs = std::clamp(std::atoi(value.c_str()), 1, 1000);
        else if (key == "YOUTUBE_PRELOAD_MB") c.yt_preload_mb = std::clamp(std::atoi(value.c_str()), 50, 1000000);
        else if (key == "SCRUB_STEP_SECONDS") c.scrub_step = std::clamp(std::atoi(value.c_str()), 1, menu::max_seek_step_seconds);
        else if (key == "SONG_BAR") c.song_bar = std::atoi(value.c_str()) != 0;
        else if (key == "BAR_X") c.bar_x = static_cast<float>(std::atof(value.c_str()));
        else if (key == "BAR_Y") c.bar_y = static_cast<float>(std::atof(value.c_str()));
        else if (key == "SPEAKER_BAR_X") c.speaker_bar_x = static_cast<float>(std::atof(value.c_str()));
        else if (key == "SPEAKER_BAR_Y") c.speaker_bar_y = static_cast<float>(std::atof(value.c_str()));
        else if (key == "BAR_WIDTH") c.bar_w = static_cast<float>(std::atof(value.c_str()));
        else if (key == "BAR_HEIGHT") c.bar_h = static_cast<float>(std::atof(value.c_str()));
        else if (key == "BAR_TEXT") c.bar_text = static_cast<float>(std::atof(value.c_str()));
        else if (key == "WHEEL_VOLUME") c.wheel_volume = std::atoi(value.c_str()) != 0;
        else if (key == "SHOW_CONTROLS") c.show_controls = std::atoi(value.c_str()) != 0;
        else if (key == "BUTTON_NAMES")
            c.button_names = upper_copy(value) == "PLAYSTATION" || upper_copy(value) == "PS" ? 1
                : upper_copy(value) == "XBOX" ? 2 : 0;
        else if (key == "PAUSE_HOLD_SECONDS") c.pause_hold_seconds = bounded_setting("pause_hold_seconds", value, c.pause_hold_seconds);
        else if (key == "REPEAT_HOLD_SECONDS") c.repeat_hold_seconds = bounded_setting("repeat_hold_seconds", value, c.repeat_hold_seconds);
        else if (key == "SOURCE_HOLD_SECONDS") c.source_hold_seconds = bounded_setting("source_hold_seconds", value, c.source_hold_seconds);
        else if (key == "VOLUME_STEP") c.volume_step = std::clamp(std::atoi(value.c_str()), 1, menu::max_wheel_volume_step);
        else if (key == "GAME_RADIO_VOLUME") c.game_radio_volume = std::clamp(std::atoi(value.c_str()), 0, 100);
        else if (key == "VOL_BAR_HEIGHT") c.vol_bar_height = static_cast<float>(std::atof(value.c_str()));
        else if (key == "VOL_BAR_SECONDS") c.vol_bar_seconds = bounded_setting("vol_bar_seconds", value, c.vol_bar_seconds);
        else if (key == "NOW_PLAYING") c.now_playing = std::clamp(std::atoi(value.c_str()), 0, 2);
        else if (key == "NOW_PLAYING_SECONDS") c.now_playing_seconds = bounded_setting("now_playing_seconds", value, c.now_playing_seconds);
        else if (key == "NOW_PLAYING_X") c.now_playing_x = static_cast<float>(std::atof(value.c_str()));
        else if (key == "NOW_PLAYING_Y") c.now_playing_y = static_cast<float>(std::atof(value.c_str()));
        else if (key == "MEDIA_SLIDER") c.media_slider = std::atoi(value.c_str());
        else if (key == "SPOTIFY_AUTO_CAR") c.spotify_auto_car = std::atoi(value.c_str()) != 0;
        else if (key == "SPOTIFY_KEEP_PAUSE") c.spotify_keep_pause = std::atoi(value.c_str()) != 0;
        else if (key == "SPOTIFY_EXIT_Y") c.spotify_exit_y = std::atoi(value.c_str()) != 0;
        else if (key == "SPOTIFY_DOUBLE_TAP") c.spotify_double_tap = std::atoi(value.c_str()) != 0;
        else if (key == "SPOTIFY_PARKED_SECONDS") c.spotify_parked_seconds = std::clamp(std::atoi(value.c_str()), 0, 3600);
        else if (key == "SPOTIFY_DOOR_MUFFLE") c.spotify_door_muffle = std::clamp(std::atoi(value.c_str()), 0, 80);
        else if (key == "SPOTIFY_DIALOGUE_VOLUME") c.spotify_dialogue_volume = std::clamp(std::atoi(value.c_str()), 0, 100);
        else if (key == "SPOTIFY_CALL_VOLUME") c.spotify_call_volume = std::clamp(std::atoi(value.c_str()), 0, 100);
        else if (key == "SPOTIFY_CUTSCENE_VOLUME") c.spotify_cutscene_volume = std::clamp(std::atoi(value.c_str()), 0, 100);
        else if (key == "SPOTIFY_FADE_MS") c.spotify_fade_ms = std::clamp(std::atoi(value.c_str()), 40, 500);
        else if (key == "SPOTIFY_HOLD_MS") c.spotify_hold_ms = std::clamp(std::atoi(value.c_str()), 0, 2000);
        else if (key == "SPOTIFY_RECOVERY_MS") c.spotify_recovery_ms = std::clamp(std::atoi(value.c_str()), 100, 3000);
        else if (key == "SPEECH_HOLD_MS") c.speech_hold_ms = std::clamp(std::atoi(value.c_str()), 0, 10000);
        else if (key == "AD_BREAKS") c.ad_breaks = std::clamp(std::atoi(value.c_str()), 0, 100);
        else if (key == "CLUB_LIGHTS") c.club_lights = std::atoi(value.c_str()) != 0;
        else if (key == "PLAY_OUTSIDE_CAR") c.play_outside = std::atoi(value.c_str()) != 0;
        else if (key == "OUTSIDE_RANGE") c.outside_range = bounded_setting("outside_range", value, c.outside_range);
        else if (key == "OUTSIDE_VOLUME") c.outside_volume = static_cast<float>(std::atof(value.c_str()));
        else if (key == "GAME_SOUND") c.game_sound = std::atoi(value.c_str()) != 0;
        else if (key == "PLAY_FROM_RADIOS") c.play_from_radios = std::atoi(value.c_str()) != 0;
        else if (key == "RADIO_RANGE") c.radio_range = bounded_setting("radio_range", value, c.radio_range);
        else if (key == "RADIO_VOLUME") c.radio_volume = static_cast<float>(std::atof(value.c_str()));
        else if (key == "SPATIAL_SOUND") c.spatial_sound = std::atoi(value.c_str()) != 0;
        else if (key == "CAR_MUFFLE") c.car_muffle = static_cast<float>(std::atof(value.c_str()));
        else if (key == "BAR_COLOR") c.bar_color = parse_color(value);
        else if (key == "LYRICS") c.lyrics = std::atoi(value.c_str()) != 0;
        else if (key == "LYRICS_NOTE") c.lyrics_note = std::atoi(value.c_str()) != 0;
        else if (key == "LYRICS_TRACK") c.lyrics_track = std::atoi(value.c_str()) != 0;
        else if (key == "LYRICS_TITLE_CHARS") c.lyrics_title_chars = std::clamp(std::atoi(value.c_str()), 0, 200);
        else if (key == "LYRICS_ARTIST_CHARS") c.lyrics_artist_chars = std::clamp(std::atoi(value.c_str()), 0, 200);
        else if (key == "LYRICS_X") c.lyrics_x = static_cast<float>(std::atof(value.c_str()));
        else if (key == "LYRICS_Y") c.lyrics_y = static_cast<float>(std::atof(value.c_str()));
        else if (key == "LYRICS_SIZE") c.lyrics_size = static_cast<float>(std::atof(value.c_str()));
        else if (key == "LYRICS_COLOR") c.lyrics_color = parse_color(value);
        else if (key == "LYRICS_BG") c.lyrics_bg = parse_color(value);
        else if (key == "LYRICS_SHADOW") c.lyrics_shadow = std::atoi(value.c_str()) != 0;
        else if (key == "LYRICS_ITALIC") c.lyrics_italic = std::atoi(value.c_str()) != 0;
        else if (key == "LYRICS_WEIGHT") c.lyrics_weight = std::clamp(std::atoi(value.c_str()), 100, 900);
        else if (key == "LYRICS_MAX_CHARS") c.lyrics_max_chars = std::clamp(std::atoi(value.c_str()), 0, 200);
        else if (key == "LYRICS_OFFSET_MS") c.lyrics_offset_ms = std::clamp(std::atoi(value.c_str()), -10000, 10000);
        else if (key == "LYRICS_FONT") c.lyrics_font = trim_config(value);
        else if (key == "COVER_ART") c.cover_art = std::atoi(value.c_str()) != 0;
        else if (key == "WHEEL_COVER") c.wheel_cover = std::clamp(std::atoi(value.c_str()), 0, 2);
    });
    if (preset) {
        for (const auto& [key, value] : preset->bindings) parse_binding(c, upper_copy(key), value);
        c.controls_device = preset->name == "auto" ? 3 : preset->name == "keyboard" ? 1 : 2;
    }
    auto same = [](float a, float b) { return std::fabs(a - b) < 0.00005f; };
    if (same(c.bar_x, 0.4490f) && same(c.bar_w, 0.0940f)) { c.bar_x = 0.4350f; c.bar_w = 0.1220f; }
    if (same(c.bar_y, 0.2800f)) c.bar_y = 0.2850f;
    if (same(c.bar_h, 0.0042f)) c.bar_h = 0.0055f;
    if (same(c.bar_text, 0.0190f)) c.bar_text = 0.0250f;
    if (same(c.speaker_bar_x, 0.4490f)) c.speaker_bar_x = 0.4350f;
    return c;
}

Config load_config(const std::filesystem::path& path)
{
    std::string text;
    return menu::read_file(path, text) ? parse_config(text) : Config{};
}

const std::string& default_ini()
{
    static const std::string text = [] {
        std::string out = "; GTA6 Custom Radio - settings\n";
        for (const auto& field : menu::fields()) out += field.key + "=" + field.def + "\n";
        // Internal startup settings intentionally have no menu row.
        out += "start_station=0\ncar_share=-1\nplace_share=-1\n";
        return out;
    }();
    return text;
}

bool ensure_config_file(const std::filesystem::path& path, std::string& error)
{
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) return add_missing_ini_keys(path, error);
    if (ec) { error = "Could not inspect radio.ini."; return false; }
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) { error = "Could not create the settings folder."; return false; }
    std::ofstream out(path, std::ios::binary | std::ios::out);
    if (!out) { error = "Could not create radio.ini."; return false; }
    out << default_ini();
    out.flush();
    if (!out) { error = "Could not write radio.ini."; return false; }
    return true;
}

bool add_missing_ini_keys(const std::filesystem::path& path, std::string& error)
{
    std::string before;
    if (!menu::read_file(path, before)) { error = "Could not load radio.ini."; return false; }
    const auto existing = menu::values(before);
    std::string next = before, additions;
    for_each_config_line(default_ini(), [&](const std::string& line) {
        const auto parsed = menu::values(line);
        if (parsed.empty() || existing.count(parsed.begin()->first)) return;
        additions += line + "\n";
    });
    if (additions.empty()) return true;
    if (!next.empty() && next.back() != '\n') next += '\n';
    next += "; --- added by a Custom Radio update ---\n" + additions;
    return menu::replace_file(path, before, next, error);
}

Config ConfigRepository::load() const { return load_config(path_); }

bool ConfigRepository::load_values(std::map<std::string, std::string>& values) const
{
    std::string text;
    if (!menu::read_file(path_, text)) return false;
    values = menu::values(text);
    menu::apply_controls_preset(values);
    return true;
}

std::string ConfigRepository::save_option(const menu::Field& field, const std::string& expected,
                                          const std::string& value)
{
    return save_options({{&field, expected, value}});
}

std::string ConfigRepository::save_options(const std::vector<menu::SettingEdit>& edits)
{
    if (edits.empty()) return {};
    std::string text, error;
    if (!menu::read_file(path_, text)) return "Could not load your radio settings.";
    const auto current = menu::values(text);
    auto preset_value = current.count("controls_preset") ? current.at("controls_preset") : std::string{};
    for (const auto& edit : edits) if (edit.field->key == "controls_preset") preset_value = edit.after;
    const auto* preset = menu::controls_preset(preset_value);
    auto next = text;
    for (const auto& edit : edits) {
        const auto& field = *edit.field;
        if (field.tier == menu::Tier::ini) return "This setting is managed in radio.ini.";
        if (preset && menu::preset_binding(field.key))
            return "Controls come from the " + preset->name + " preset. Set Controls preset to Custom to change them.";
        if (!menu::valid(field, edit.after)) return "Invalid setting.";
        const auto found = current.find(field.key);
        const auto& actual = found == current.end() ? field.def : found->second;
        if (actual != edit.before) {
            if ((field.key != "volume" && field.key != "game_radio_volume") ||
                !menu::valid(field, actual) || !menu::valid(field, edit.before) ||
                std::atoi(actual.c_str()) != std::atoi(edit.before.c_str()))
                return "Changed outside the menu. Close and reopen.";
        }
        if (hooks_.preflight)
            if (auto failure = hooks_.preflight(field, edit.after); !failure.empty()) return failure;
        next = menu::edited(next, field.key, edit.after);
    }
    bool preload_follows = false;
    {
        const auto after = menu::values(next);
        auto number = [&](const char* key) {
            const auto found = after.find(key);
            return std::atoi((found == after.end() ? menu::field(key)->def : found->second).c_str());
        };
        const int cache = number("youtube_cache_mb"), preload = number("youtube_preload_mb");
        bool sets_preload = false, sets_cache = false;
        for (const auto& edit : edits) {
            sets_preload |= edit.field->key == "youtube_preload_mb";
            sets_cache |= edit.field->key == "youtube_cache_mb";
        }
        if (sets_preload && cache > 0 && preload > cache)
            return "The preload can't be more than the cache size (" + std::to_string(cache) + " MiB).";
        const int lowest = static_cast<int>(menu::field("youtube_preload_mb")->low);
        if (sets_cache && !sets_preload && cache >= lowest && preload > cache) {
            next = menu::edited(next, "youtube_preload_mb", std::to_string(cache));
            preload_follows = true;
        }
    }
    const Config committed = parse_config(next);
    if (!menu::replace_file(path_, text, next, error)) return error;
    for (const auto& edit : edits) {
        if (edit.field->restart) continue;
        const auto& field = *edit.field;
#define CONFIG_LIVE(name, member) if (field.key == name) g_cfg.member = committed.member;
#include "config_live.inc"
#undef CONFIG_LIVE
    }
    if (preload_follows) g_cfg.yt_preload_mb = committed.yt_preload_mb;
    for (const auto& edit : edits) if (!edit.field->restart) apply_live_option(*edit.field, hooks_);
    return {};
}
} // namespace fm

extern "C" int radio_logging_enabled()
{
    return fm::g_logging_enabled.load(std::memory_order_relaxed) ? 1 : 0;
}
