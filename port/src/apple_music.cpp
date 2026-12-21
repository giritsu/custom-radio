// Apple Music integration uses actual Apple Music/iTunes/Cider MPRIS players on Linux.
// The legacy "window" entry points remain source-compatible, backed by MPRIS rather than fake UI automation.
#include "apple_music.hpp"
#include "platform/base.hpp"
#include "platform/media_mpris.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <memory>
#include <mutex>

namespace fm {
namespace {

LogFn g_log = nullptr;
std::mutex g_bus_mu;
std::unique_ptr<platform::MediaMpris> g_bus;
std::string g_apple_player;
std::atomic<bool> g_running{false};

#define LOG_APPLE(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

std::wstring lower(std::wstring value)
{
    for (wchar_t& c : value) c = static_cast<wchar_t>(std::towlower(c));
    return value;
}

std::string pick_player(platform::MediaTrack* result)
{
    if (!g_bus) return {};
    std::string fallback;
    platform::MediaTrack fallback_track;
    try {
        for (const std::string& name : g_bus->players()) {
            platform::MediaTrack track;
            try { track = g_bus->read(name); } catch (...) { continue; }
            const std::string lower_name = name;
            if (platform::media_player_kind(2, lower_name, track) == 1) {
                if (fallback.empty()) { fallback = name; fallback_track = track; }
                // Prefer an existing selection while it is still present.
                if (name == g_apple_player) {
                    if (result) *result = std::move(track);
                    return name;
                }
            }
        }
    } catch (...) {}
    if (result) *result = std::move(fallback_track);
    return fallback;
}

} // namespace

void apple_music_init(LogFn log)
{
    g_log = log;
    std::lock_guard lock(g_bus_mu);
    if (!g_bus) {
        try { g_bus = std::make_unique<platform::MediaMpris>(); }
        catch (const std::exception& e) { LOG_APPLE("media: Apple Music MPRIS unavailable: %s", e.what()); }
    }
}

void apple_music_tick()
{
    std::lock_guard lock(g_bus_mu);
    platform::MediaTrack ignored;
    const std::string name = pick_player(&ignored);
    if (!name.empty()) g_apple_player = name;
    g_running = !name.empty();
}

bool apple_is_app(const std::wstring& id)
{
    const std::string name = platform::narrow(lower(id));
    return name.find("applemusic") != std::string::npos || name.find("apple-music") != std::string::npos ||
           name.find("itunes") != std::string::npos || name.find("cider") != std::string::npos;
}

std::vector<std::wstring> apple_mixer_names()
{
    return {L"cider", L"cider-2", L"apple-music", L"applemusic", L"itunes"};
}

int apple_capture_exe_rank(const wchar_t* exe)
{
    if (!exe) return 0;
    const std::wstring name = lower(exe);
    if (name == L"cider" || name == L"cider-2") return 3;
    if (name == L"apple-music" || name == L"applemusic") return 2;
    if (name == L"itunes") return 1;
    return 0;
}
bool apple_is_capture_exe(const wchar_t* exe) { return apple_capture_exe_rank(exe) > 0; }

void apple_launch_app()
{
    std::string error;
    if (!platform::media_launch_app(2, error)) LOG_APPLE("media: could not start Apple Music/Cider: %s", error.c_str());
}

void apple_clean_artist(std::wstring& artist)
{
    const size_t separator = artist.find(L" \u2014 ");
    if (separator != std::wstring::npos) artist.resize(separator);
}

bool apple_seek_uia(double target_s, double len_s)
{
    std::lock_guard lock(g_bus_mu);
    platform::MediaTrack track;
    const std::string player = pick_player(&track);
    if (player.empty()) return false;
    if (len_s > 0) target_s = std::clamp(target_s, 0.0, len_s);
    try { return g_bus->seek_to(player, track, static_cast<int64_t>(std::max(0.0, target_s) * 1e6)); }
    catch (...) { return false; }
}

bool apple_window_running()
{
    apple_music_tick();
    return g_running.load();
}

void apple_window_leave(AppleWindowController& ctl, const AppleWindowHost& host)
{
    if (!ctl.active) return;
    std::lock_guard lock(g_bus_mu);
    if (ctl.have && ctl.state.playing && !g_apple_player.empty()) {
        try { g_bus->command(g_apple_player, "Pause"); } catch (...) {}
    }
    if (host.release_mixer) host.release_mixer();
    const unsigned id = ctl.song_id;
    ctl = {};
    ctl.song_id = id;
    g_apple_player.clear();
}

void apple_window_step(AppleWindowController& ctl, bool want_play, float volume, int seek_ms,
                       const std::vector<AppleWindowCmd>& cmds, const AppleWindowHost& host)
{
    ctl.active = true;
    std::lock_guard lock(g_bus_mu);
    if (!g_bus) {
        try { g_bus = std::make_unique<platform::MediaMpris>(); }
        catch (const std::exception& e) { LOG_APPLE("media: Apple Music MPRIS unavailable: %s", e.what()); return; }
    }
    platform::MediaTrack track;
    const std::string player = pick_player(&track);
    ctl.have = !player.empty();
    ctl.state = {};
    if (player.empty()) return;
    g_apple_player = player;

    try {
        for (const AppleWindowCmd command : cmds) {
            if (command == AppleWindowCmd::next) {
                if (!g_bus->command(player, "Next")) LOG_APPLE("media: Apple Music player does not allow Next");
            } else if (command == AppleWindowCmd::prev) {
                if (!g_bus->command(player, "Previous")) LOG_APPLE("media: Apple Music player does not allow Previous");
            } else if (!g_bus->set_shuffle(player, track.shuffle ? false : true)) {
                LOG_APPLE("media: Apple Music player exposes no MPRIS Shuffle property");
            }
        }
        const bool playing = track.status == "Playing";
        if (want_play != playing) {
            if (!g_bus->command(player, want_play ? "Play" : "Pause"))
                LOG_APPLE("media: Apple Music player rejected play/pause");
        }
        if (seek_ms) {
            int64_t to = std::max<int64_t>(0, track.position_us + static_cast<int64_t>(seek_ms) * 1000);
            if (track.length_us > 0 && to >= track.length_us) g_bus->command(player, "Next");
            else if (!g_bus->seek_to(player, track, to)) LOG_APPLE("media: Apple Music player does not support seeking");
        }
        if (host.set_mixer) host.set_mixer(volume, ctl.unmute_next);
        ctl.unmute_next = false;
    } catch (const std::exception& e) { LOG_APPLE("media: Apple Music command failed: %s", e.what()); }

    const uint64_t now = platform::ticks();
    const std::wstring key = platform::widen(track.id + '\x1f' + track.title + '\x1f' + track.artist);
    if (key != ctl.key) {
        ctl.key = key;
        ++ctl.song_id;
        ctl.base_pos = track.position_us / 1e6;
        ctl.base_tick = now;
    }
    const bool playing = track.status == "Playing";
    double position = ctl.base_pos + (playing ? (now - ctl.base_tick) / 1000.0 : 0.0);
    if (std::fabs(position - track.position_us / 1e6) > 1.5 || !playing) {
        position = track.position_us / 1e6;
        ctl.base_pos = position;
        ctl.base_tick = now;
    }
    ctl.state.found = true;
    ctl.state.playing = playing;
    ctl.state.title = track.title;
    std::wstring artist = platform::widen(track.artist);
    apple_clean_artist(artist);
    ctl.state.artist = platform::narrow(artist);
    ctl.state.len_s = std::max<int64_t>(0, track.length_us) / 1e6;
    ctl.state.pos_s = ctl.state.len_s > 0 ? std::clamp(position, 0.0, ctl.state.len_s) : std::max(0.0, position);
    ctl.state.song_id = ctl.song_id + 1000000;
    ctl.last_pos_s = track.position_us / 1e6;
    ctl.has_song = !track.title.empty();
    ctl.known_play = !track.status.empty();
    ctl.last_want = want_play;
    ctl.next_poll = now + 250;
}

} // namespace fm
