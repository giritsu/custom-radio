// Native Linux media providers: Spotify, Apple Music/Cider and TIDAL over their own MPRIS sessions.
#include "spotify.hpp"
#include "apple_music.hpp"
#include "spotify_capture.hpp"
#include "platform/base.hpp"
#include "platform/http.hpp"
#include "platform/media_mpris.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>
#include <thread>

namespace fm {
namespace {

using platform::MediaMpris;
using platform::MediaTrack;

enum Command : int { next = 1, previous = 2, repeat_off = 5, repeat_on = 100 };

LogFn g_log = nullptr;
SpotifySelection g_selection;
std::thread g_service;
std::mutex g_service_mu;
std::condition_variable g_service_cv;
bool g_available = false, g_capture = false, g_stopping = false;
std::atomic<bool> g_quit{false};
std::mutex g_mu;
SpotifyState g_state;
std::deque<int> g_cmds;
std::atomic<bool> g_want_play{false};
std::atomic<bool> g_direct_volume{false};
std::atomic<float> g_volume{1.0f};
std::atomic<int> g_seek_ms{0};
std::atomic<int> g_shuffle{-1};   // desired MPRIS Shuffle: -1 unknown, 0 off, 1 on

#define LOG_MEDIA(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

void queue(int command)
{
    std::lock_guard lock(g_mu);
    g_cmds.push_back(command);
}

std::string percent_decode(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            const int a = hex(text[i + 1]), b = hex(text[i + 2]);
            if (a < 0 || b < 0) return {};
            out.push_back(static_cast<char>((a << 4) | b));
            i += 2;
        } else if (text[i] == 0) return {};
        else out.push_back(text[i]);
    }
    return out;
}

std::shared_ptr<const std::vector<uint8_t>> artwork_bytes(const std::string& uri)
{
    constexpr size_t limit = 8u << 20;
    if (uri.empty()) return {};
    std::vector<uint8_t> bytes;
    if (uri.starts_with("file://")) {
        std::string path = percent_decode(std::string_view(uri).substr(7));
        if (path.starts_with("localhost/")) path.erase(0, 9);
        if (path.empty() || path.front() != '/') return {};
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) return {};
        const std::streamoff length = file.tellg();
        if (length <= 0 || static_cast<uint64_t>(length) > limit) return {};
        bytes.resize(static_cast<size_t>(length));
        file.seekg(0);
        file.read(reinterpret_cast<char*>(bytes.data()), length);
        if (!file) return {};
    } else if (uri.starts_with("https://") || uri.starts_with("http://")) {
        platform::HttpConn http;
        if (http.open(platform::widen(uri), g_log) != 200) return {};
        uint8_t buffer[16384];
        for (;;) {
            const size_t got = http.read(buffer, std::min(sizeof buffer, limit + 1 - bytes.size()));
            if (!got) break;
            bytes.insert(bytes.end(), buffer, buffer + got);
            if (bytes.size() > limit) return {};
        }
        if (bytes.empty()) return {};
    } else return {};
    return std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
}

std::string track_key(const MediaTrack& track)
{
    return track.id + '\x1f' + track.title + '\x1f' + track.artist;
}

// Offloads HTTP artwork fetches from the MPRIS control loop so slow CDNs
// never stall Play/Pause/Next/Seek commands.
class AsyncArtFetcher {
public:
    AsyncArtFetcher()
        : worker_([this] { loop(); }) {}

    ~AsyncArtFetcher()
    {
        {
            std::lock_guard lock(mu_);
            stop_ = true;
        }
        cv_.notify_one();
        if (worker_.joinable()) worker_.join();
    }

    void request(std::string uri)
    {
        {
            std::lock_guard lock(mu_);
            ++gen_;
            pending_ = std::move(uri);
            has_work_ = true;
        }
        cv_.notify_one();
    }

    void cancel()
    {
        std::lock_guard lock(mu_);
        ++gen_;
        pending_.clear();
        has_work_ = false;
    }

private:
    void loop()
    {
        for (;;) {
            std::string uri;
            uint64_t seq = 0;
            {
                std::unique_lock lock(mu_);
                cv_.wait(lock, [this] { return stop_ || has_work_; });
                if (stop_) return;
                uri = std::move(pending_);
                seq = gen_;
                has_work_ = false;
            }
            auto bytes = artwork_bytes(uri);
            std::lock_guard lock(mu_);
            if (stop_ || seq != gen_) continue;
            std::lock_guard state_lock(g_mu);
            g_state.art = std::move(bytes);
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::string pending_;
    uint64_t gen_ = 0;
    bool has_work_ = false;
    bool stop_ = false;
    std::thread worker_;
};

void run()
{
    AsyncArtFetcher art_fetcher;
    std::unique_ptr<MediaMpris> bus;
    try {
        bus = std::make_unique<MediaMpris>();
    } catch (const std::exception& e) {
        LOG_MEDIA("media: MPRIS unavailable: %s", e.what());
        return;
    }

    std::string player, last_key, last_art;
    std::shared_ptr<const std::vector<uint8_t>> cached_art;
    MediaTrack track;
    int current_target = 0;
    uint32_t current_activation = 0;
    unsigned song_id = 0;
    bool launched = false, missing_logged = false, user_paused = false, seen_playing = false;
    int last_want = -1;
    uint64_t my_pause_at = 0, poll_at = 0, position_at = 0, play_asked_at = 0;
    double position_base = 0;
    bool repeat_enabled = false;
    int repeat_left = 0;
    unsigned repeat_song = 0;
    uint64_t repeat_jump_at = 0;
    bool changed_direct_volume = false;
    double original_direct_volume = 1.0;
    int shuffle_applied = -1;

    auto clear_player = [&] {
        if (!player.empty()) {
            if (changed_direct_volume && track.has_volume) {
                try { bus->set_volume(player, original_direct_volume); } catch (...) {}
            }
            platform::media_publish_selected_pid(current_target, 0);
        }
        player.clear();
        last_key.clear();
        last_art.clear();
        art_fetcher.cancel();
        cached_art.reset();
        track = {};
        changed_direct_volume = false;
        launched = missing_logged = user_paused = seen_playing = false;
        last_want = -1;
        poll_at = position_at = 0;
        position_base = 0;
        repeat_enabled = false;
        shuffle_applied = -1;
    };

    auto publish = [&](int target) {
        std::lock_guard lock(g_mu);
        g_state.target = target;
        if (player.empty()) {
            g_state.found = false;
            g_state.desktop_app = false;
            g_state.art.reset();
        }
    };

    while (!g_quit.load(std::memory_order_relaxed)) {
        platform::sleep_ms(40);
        const uint64_t now = platform::ticks();
        const uint32_t activation = g_selection.current();
        const int target = SpotifySelection::target(activation);
        const std::string_view preferred = SpotifySelection::player(activation);
        if (activation != current_activation) {
            if (!player.empty() && current_target) {
                try { bus->command(player, "Pause"); } catch (...) {}
                LOG_MEDIA("media: %s: pausing on source change", platform::media_target_name(current_target).c_str());
                my_pause_at = now;
            }
            clear_player();
            current_activation = activation;
            current_target = target;
            {
                std::lock_guard lock(g_mu);
                g_state = {};
                g_state.target = target;
                g_cmds.clear();
                g_seek_ms = 0;
            }
        }
        if (!target) {
            clear_player();
            continue;
        }

        bool need_pick = player.empty() || now >= poll_at;
        if (need_pick) {
            poll_at = now + 500;
            std::string app_player, web_player, old_player = player;
            MediaTrack app_track, web_track;
            bool app_playing = false;
            try {
                for (const std::string& name : bus->players()) {
                    MediaTrack candidate;
                    // App identity needs no metadata. Read once anyway: web identity and capabilities need it.
                    try { candidate = bus->read(name); } catch (...) { continue; }
                    const int kind = platform::media_player_kind(target, name, candidate);
                    if (kind == 1 && preferred != "browser") {
                        if (target == 4) {
                            // The Media app source plays whichever other app/browser is playing now.
                            const bool playing = candidate.status == "Playing";
                            if (app_player.empty() || (playing && !app_playing)) {
                                app_player = name;
                                app_track = std::move(candidate);
                                app_playing = playing;
                            }
                        } else if (app_player.empty()) {
                            app_player = name;
                            app_track = std::move(candidate);
                        }
                    } else if (kind == 2 && web_player.empty()) {
                        web_player = name;
                        web_track = std::move(candidate);
                    }
                }
            } catch (const std::exception& e) {
                LOG_MEDIA("media: could not list MPRIS players: %s", e.what());
            }
            const bool app_only = preferred == "app" || preferred == "window";
            std::string chosen = !app_player.empty() ? app_player : (!app_only ? web_player : std::string());
            MediaTrack chosen_track = !app_player.empty() ? app_track : web_track;
            if (preferred == "browser" && !web_player.empty()) {
                chosen = web_player;
                chosen_track = web_track;
            }
            if (chosen != old_player) {
                if (!old_player.empty() && changed_direct_volume && track.has_volume) {
                    try { bus->set_volume(old_player, original_direct_volume); } catch (...) {}
                }
                player = chosen;
                track = std::move(chosen_track);
                last_key.clear();
                last_art.clear();
                art_fetcher.cancel();
                cached_art.reset();
                {
                    std::lock_guard lock(g_mu);
                    g_state.art.reset();
                }
                changed_direct_volume = false;
                last_want = -1;
                user_paused = seen_playing = false;
                repeat_enabled = false;
                shuffle_applied = -1;
                if (!player.empty()) {
                    LOG_MEDIA("media: %s: using MPRIS player '%s'", platform::media_target_name(target).c_str(), player.c_str());
                    try { platform::media_publish_selected_pid(target, bus->pid(player)); } catch (...) { platform::media_publish_selected_pid(target, 0); }
                } else platform::media_publish_selected_pid(target, 0);
            } else if (!player.empty()) {
                try { track = bus->read(player); }
                catch (...) { clear_player(); }
            }
        }

        if (player.empty()) {
            if (!missing_logged) {
                missing_logged = true;
                LOG_MEDIA("media: no identified %s MPRIS player is open", platform::media_target_name(target).c_str());
            }
            if (g_want_play.load() && SpotifySelection::should_launch(activation, true, launched) &&
                activation == g_selection.current() && !g_quit.load()) {
                launched = true;
                std::string error;
                if (platform::media_launch_app(target, error)) LOG_MEDIA("media: starting %s", platform::media_target_name(target).c_str());
                else LOG_MEDIA("media: could not start %s: %s", platform::media_target_name(target).c_str(), error.c_str());
            }
            publish(target);
            std::lock_guard lock(g_mu);
            g_cmds.clear();
            continue;
        }
        missing_logged = false;
        const bool playing = track.status == "Playing";
        const bool want = g_want_play.load();
        const int kind = platform::media_player_kind(target, player, track);

        // Browsers always play directly; desktop apps do so when game_sound is off
        // (no PipeWire capture active) or after capture has definitively failed.
        // MPRIS Volume is a real player command, and its old value is restored on pause/source changes.
        const bool direct = kind == 2 || spotcap_failed(target) || g_direct_volume.load();
        if (direct && want && track.has_volume) {
            const float desired = g_volume.load();
            if (!changed_direct_volume) {
                original_direct_volume = track.volume;
                changed_direct_volume = true;
            }
            if (std::fabs(track.volume - desired) > 0.004) {
                try { if (bus->set_volume(player, desired)) track.volume = desired; } catch (...) {}
            }
        } else if (changed_direct_volume && track.has_volume) {
            try { bus->set_volume(player, original_direct_volume); } catch (...) {}
            changed_direct_volume = false;
        }

        std::deque<int> commands;
        {
            std::lock_guard lock(g_mu);
            commands.swap(g_cmds);
        }
        for (const int command : commands) {
            try {
                if (command == next) {
                    if (!bus->command(player, "Next")) LOG_MEDIA("media: %s does not allow Next", player.c_str());
                } else if (command == previous) {
                    if (!bus->command(player, "Previous")) LOG_MEDIA("media: %s does not allow Previous", player.c_str());
                } else if (command == repeat_off) {
                    repeat_enabled = false;
                } else if (command >= repeat_on) {
                    repeat_enabled = true;
                    repeat_left = command - repeat_on > 0 ? command - repeat_on : -1;
                    repeat_song = song_id;
                    repeat_jump_at = 0;
                }
            } catch (const std::exception& e) { LOG_MEDIA("media: command failed on %s: %s", player.c_str(), e.what()); }
            poll_at = 0;
        }
        // Shuffle is state, not a one-shot command: apply it whenever the setting or the
        // connected player changes, so a toggle made before the player was found is kept.
        const int wanted_shuffle = g_shuffle.load(std::memory_order_relaxed);
        if (wanted_shuffle >= 0 && wanted_shuffle != shuffle_applied) {
            bool applied = false;
            try { applied = bus->set_shuffle(player, wanted_shuffle == 1); } catch (...) {}
            if (!applied) LOG_MEDIA("media: %s exposes no usable MPRIS Shuffle property", player.c_str());
            shuffle_applied = wanted_shuffle;
        }

        if (want != last_want) {
            last_want = want ? 1 : 0;
            if (!want) {
                // Always send Pause, even when the last 500 ms metadata poll said Paused:
                // a stale status must never leave the desktop app playing after tune-away.
                try { bus->command(player, "Pause"); } catch (...) {}
                LOG_MEDIA("media: %s: pausing", platform::media_target_name(target).c_str());
                my_pause_at = now;
            } else if (!user_paused && (!playing || now - my_pause_at < 3000)) {
                try { bus->command(player, "Play"); } catch (...) {}
                LOG_MEDIA("media: %s: resuming", platform::media_target_name(target).c_str());
                play_asked_at = now;
            }
        } else if (want && !user_paused && !playing && now - my_pause_at < 6000 &&
                   now - play_asked_at >= 700) {
            // A Play that reaches the player while its own pause is still landing can be dropped:
            // ask again for a few seconds after Custom's pause only (a pause made in the app is kept).
            try { bus->command(player, "Play"); } catch (...) {}
            play_asked_at = now;
            LOG_MEDIA("media: %s: asked to play again (the last play came while it was still pausing)",
                      platform::media_target_name(target).c_str());
        } else if (want && seen_playing && !playing && now - my_pause_at >= 3000) {
            // Only a transition after observed playback is an external pause. A delayed Play response
            // must not be misclassified and permanently suppress the request.
            user_paused = true;
        }
        if (playing) { user_paused = false; seen_playing = true; }

        if (const int delta = g_seek_ms.exchange(0)) {
            const int64_t from = track.position_us;
            const int64_t to = std::max<int64_t>(0, from + static_cast<int64_t>(delta) * 1000);
            try {
                if (track.length_us > 0 && to >= track.length_us && repeat_enabled && song_id == repeat_song) {
                    if (bus->seek_to(player, track, 0)) {
                        track.position_us = 0;
                        if (repeat_left > 0 && --repeat_left == 0) repeat_enabled = false;
                    }
                } else if (track.length_us > 0 && to >= track.length_us) {
                    bus->command(player, "Next");
                    poll_at = 0;
                } else if (bus->seek_to(player, track, to)) {
                    track.position_us = to;
                    poll_at = now + 250;
                } else {
                    LOG_MEDIA("media: %s does not support MPRIS seeking", player.c_str());
                }
            } catch (const std::exception& e) { LOG_MEDIA("media: seek failed: %s", e.what()); }
            position_base = std::max<int64_t>(0, track.position_us) / 1e6;
            position_at = now;
        }

        const std::string key = track_key(track);
        const bool song_changed = key != last_key;
        if (song_changed) {
            ++song_id;
            last_key = key;
            position_at = now;
            position_base = track.position_us / 1e6;
            if (repeat_enabled && song_id != repeat_song) repeat_enabled = false;
            LOG_MEDIA("media: %s reports %s, song '%s', artist '%s'", platform::media_target_name(target).c_str(),
                      track.status.c_str(), track.title.c_str(), track.artist.c_str());
        }
        const bool art_changed = track.artwork != last_art;
        if (art_changed) {
            last_art = track.artwork;
            if (track.artwork.empty() || track.artwork.starts_with("file://")) {
                art_fetcher.cancel();
                cached_art = artwork_bytes(track.artwork);
                std::lock_guard lock(g_mu);
                g_state.art = cached_art;
            } else {
                cached_art.reset();
                {
                    std::lock_guard lock(g_mu);
                    g_state.art.reset();
                }
                art_fetcher.request(track.artwork);
            }
        }

        double position = position_base + (playing ? (now - position_at) / 1000.0 : 0.0);
        // Every MPRIS refresh re-anchors drift; track metadata is authoritative between interpolated seconds.
        if (!playing || std::fabs(position - track.position_us / 1e6) > 1.5) {
            position = track.position_us / 1e6;
            position_base = position;
            position_at = now;
        }
        const double length = std::max<int64_t>(0, track.length_us) / 1e6;
        if (length > 0) position = std::clamp(position, 0.0, length);
        else position = std::max(0.0, position);

        {
            std::lock_guard lock(g_mu);
            g_state.target = target;
            g_state.found = true;
            g_state.playing = playing;
            g_state.desktop_app = kind == 1;
            g_state.title = track.title;
            g_state.artist = track.artist;
            g_state.len_s = length;
            g_state.pos_s = position;
            g_state.song_id = song_id;
            g_state.repeat = repeat_enabled && song_id == repeat_song;
        }
        if (repeat_enabled && song_id == repeat_song && playing && length > 3 && position >= length - 1.0 && now - repeat_jump_at > 3000) {
            try {
                if (bus->seek_to(player, track, 0)) {
                    repeat_jump_at = now;
                    if (repeat_left > 0 && --repeat_left == 0) repeat_enabled = false;
                    position_base = 0;
                    position_at = now;
                }
            } catch (...) {}
        }
    }
    if (!player.empty()) {
        try { bus->command(player, "Pause"); } catch (...) {}
    }
    clear_player();
    platform::media_publish_selected_pid(current_target, 0);
}

bool (*g_app_installed_probe)(int) = nullptr;

} // namespace

void spotify_set_available(bool spotify, bool apple, bool tidal, bool media_app)
{
    {
        std::lock_guard lock(g_service_mu);
        g_available = spotify || apple || tidal || media_app;
        g_capture = g_available;
    }
    g_service_cv.notify_one();
}

bool streaming_app_installed(int target)
{
    if (g_app_installed_probe) return g_app_installed_probe(target);
    return platform::media_app_installed(target);
}
void set_app_installed_probe(bool (*probe)(int)) { g_app_installed_probe = probe; }
void spotify_set_preferences(const std::string& player, bool launch) { g_selection.preferences(player, launch); }
void spotify_set_apple_preferences(const std::string& player, bool launch) { g_selection.apple_preferences(player, launch); }
void spotify_set_tidal_launch(bool launch) { g_selection.tidal_preferences("auto", launch); }

void spotify_start(LogFn log, const SpotifyConfig& cfg)
{
    if (g_service.joinable()) return;
    g_log = log;
    g_selection.preferences(cfg.player, cfg.launch);
    g_selection.apple_preferences(cfg.apple_player, cfg.apple_launch);
    g_selection.tidal_preferences("auto", cfg.tidal_launch);
    g_stopping = false;
    g_service = std::thread([] {
        std::thread controller;
        bool capture = false;
        for (;;) {
            std::unique_lock lock(g_service_mu);
            g_service_cv.wait(lock, [&] { return g_stopping || g_available != controller.joinable() || g_capture != capture; });
            const bool stopping = g_stopping;
            const bool media = !stopping && g_available;
            const bool cap = !stopping && g_capture;
            lock.unlock();
            if (!media && controller.joinable()) {
                g_quit = true;
                controller.join();
                std::lock_guard state(g_mu);
                g_state = {};
                g_cmds.clear();
                g_seek_ms = 0;
            }
            if (cap != capture) {
                if (cap) spotcap_start(g_log); else spotcap_stop();
                capture = cap;
            }
            if (media && !controller.joinable()) {
                g_quit = false;
                controller = std::thread(run);
            }
            if (stopping) return;
        }
    });
}

void spotify_window_closed()
{
    g_quit = true;
    {
        std::lock_guard lock(g_service_mu);
        g_available = false;
        g_capture = false;
    }
    g_service_cv.notify_one();
}

void spotify_stop()
{
    {
        std::lock_guard lock(g_service_mu);
        g_stopping = true;
    }
    g_service_cv.notify_one();
    if (g_service.joinable()) g_service.join();
    g_selection.select(0);
}

void spotify_set_active(int target) { g_selection.select(target); }
void spotify_set_playing(bool playing) { g_want_play = playing; }
void spotify_next() { queue(next); }
void spotify_prev() { queue(previous); }
void spotify_seek_by(int ms) { g_seek_ms += ms; }
void spotify_set_shuffle(bool on) { g_shuffle.store(on ? 1 : 0, std::memory_order_relaxed); }
void spotify_repeat(bool on, int times) { queue(on ? repeat_on + std::clamp(times, 0, 99) : repeat_off); }
void spotify_set_direct(bool direct) { g_direct_volume = direct; }
void spotify_set_volume(float value) { g_volume = std::clamp(value, 0.0f, 1.0f); }

SpotifyState spotify_state()
{
    std::lock_guard lock(g_mu);
    return g_state;
}

} // namespace fm
