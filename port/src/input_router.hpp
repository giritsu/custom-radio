#pragma once

#include "config.hpp"
#include "input_keys.hpp"
#include "radio_engine.hpp"

#include <algorithm>
#include <cstdint>
#include <string>

namespace fm::input {
enum class PlaybackContext : unsigned char { anytime, wheel, speaker };

// These are observations of the real game, not input guesses. PengVIn's adapter
// must supply focused/pause state, confirmed wheel or speaker visibility, Custom
// selection and active local playback. Unknown values must remain false.
struct Context {
    bool focused = false;
    bool game_paused = false;
    bool settings_open = false;
    PlaybackContext playback = PlaybackContext::anytime;
    bool custom_selected = false;
    bool custom_active = false;
    // Multiple stations: the source button switches members of a group (or does nothing on
    // Custom / a single station) instead of cycling the shared engine's source list.
    bool (*change_source)(void* context, bool next) = nullptr;
    void* source_context = nullptr;
};

struct Effects {
    bool toggle_custom = false;
    bool pause_changed = false, paused = false;
    bool source_changed = false, track_changed = false;
    bool shuffle_changed = false, repeat_changed = false;
    bool volume_changed = false, game_volume_changed = false;
    int seek_ms = 0;
    int volume = 0, game_volume = 0;
};

class ControlRouter {
public:
    explicit ControlRouter(ConfigRepository* config = nullptr) : config_(config) {}
    Effects tick(const Frame& frame, const Context& context);
    void set_game_volume(int value) { game_volume_ = std::clamp(value, 0, 100); }
    int game_volume() const { return game_volume_; }
    bool user_paused() const { return paused_; }
    void set_user_paused(bool value) { paused_ = value; g_engine.set_playing(!value); }
    void flush_volume(std::uint64_t now, bool force = false);

private:
    struct PendingSave { std::uint64_t due = 0; unsigned failures = 0; };
    struct Hold {
        enum Gesture { none, tap, hold };
        bool down = false, armed = false, fired = false;
        std::uint64_t since = 0;
        Gesture poll(std::uint16_t chord, bool has_tap, bool has_hold, std::uint64_t hold_ms,
                     bool open, std::uint16_t pad, std::uint64_t now);
    };

    bool hold_shared(std::uint16_t chord) const;
    bool pause_shares_repeat() const;
    bool anytime_pause(const Frame& frame);
    int adjust_volume(bool custom, int delta, std::uint64_t now, bool& changed);
    void toggle_repeat();

    ConfigRepository* config_ = nullptr;
    std::uint16_t previous_pad_ = 0;
    Keys focused_keys_{};
    bool gate_enabled_ = false;
    std::uint16_t blocked_ = 0;
    bool paused_ = false;
    int game_volume_ = 100;
    PendingSave custom_save_, builtin_save_;
    std::string volume_error_;

    Hold anytime_pause_hold_, next_song_, prev_song_, next_source_, prev_source_, pause_hold_, repeat_hold_;
    unsigned seek_blocked_ = 0;
    int seek_direction_ = 0;
    std::uint64_t seek_repeat_at_ = 0;
    int volume_direction_ = 0;
    std::uint64_t volume_repeat_at_ = 0;
};
} // namespace fm::input
