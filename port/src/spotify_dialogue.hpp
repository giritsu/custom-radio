#pragma once
#include <algorithm>
#include <cmath>

namespace fm {
// Custom Radio 1.9.2 pauses other sources during a connected call.
// Direct Spotify uses its call slider instead. Never force a manual pause off.
// keep (pause_on_calls=0): nothing pauses for a call (#139).
struct CallPlayback {
    double next = 0.0;
    bool direct = false, connected = false, keep = false;
    template<class Query>
    void update(double dt, bool spotify_direct, Query query) {
        next -= std::isfinite(dt) ? (std::max)(0.0, dt) : 0.0;
        if (next <= 0.0 || direct != spotify_direct) {
            direct = spotify_direct;
            connected = query();
            next = direct ? 0.03 : 0.25;
        }
    }
    bool running(bool user_paused, bool game_paused, bool focused, bool pause_unfocused) const {
        return !user_paused && !game_paused && (focused || !pause_unfocused) &&
               (!connected || direct || keep);
    }
};

// Direct Spotify only. Phone calls have their own gain even during scenes.
// Sample on the game thread, interpolate in seconds and avoid stacking fades.
struct FadeTimes {
    int attack_ms = 120, hold_ms = 600, recovery_ms = 900;
    int longest_hold_ms = 2000;
};
// Your character talks in short lines with gaps of a second or two: with the short wait the volume went up and down
// with every line. After speech it waits at least this long (speech_hold_ms); calls and cutscenes keep their own time.
inline int hold_after(bool speech, int hold_ms, int speech_hold_ms) {
    return speech ? (std::max)(hold_ms, speech_hold_ms) : hold_ms;
}
struct SpotifyDialogue {
    static constexpr int default_level = 25;
    double remaining = 0.0, poll_in = 0.0;
    double from = 1.0, current = 1.0, target = 1.0, elapsed = 0.0;
    int requested = -1;
    bool low() const { return current < 0.999999; }

    static int choose(bool phone, bool scene, bool speech, int call_level, int scene_level, int dialogue_level) {
        return phone ? call_level : scene ? scene_level : speech ? dialogue_level : -1;
    }
    void ramp(double to, double dt, FadeTimes t) {
        if (target != to) {
            from = current;
            elapsed = 0;
            target = to;
        }
        if (current == target) return;
        const int ms = target < from ? std::clamp(t.attack_ms, 40, 500)
                                     : std::clamp(t.recovery_ms, 100, 3000);
        elapsed += dt;
        const double ratio = (std::min)(1.0, elapsed * 1000.0 / ms);
        current = ratio >= 1.0 ? target : from + ratio * (target - from);
    }
    template<class Detect>
    float mix(bool enabled, double dt, Detect detect, FadeTimes times) {
        if (!enabled) {
            *this = {};
            return 1.0f;
        }
        dt = std::isfinite(dt) ? std::clamp(dt, 0.0, 0.25) : 0.0;
        poll_in -= dt;
        if (poll_in <= 0.0) {
            requested = std::clamp(detect(), -1, 100);
            poll_in = 0.03;
        }
        if (requested >= 0) {
            remaining = requested == 100 ? 0.0 : std::clamp(times.hold_ms, 0, (std::max)(2000, times.longest_hold_ms)) / 1000.0;
            ramp(requested / 100.0, dt, times);
        } else {
            const double held = (std::min)(remaining, dt);
            remaining -= held;
            if (dt > held) ramp(1.0, dt - held, times);
        }
        return static_cast<float>(current);
    }
    template<class Detect>
    float tick(bool enabled, double dt, Detect detect, int level = default_level) {
        return mix(enabled && level < 100, dt, [&] { return detect() ? (std::max)(level, 0) : -1; }, {});
    }
    static float direct(int media, float base, float factor) {
        return media == 1 ? base * factor : base;
    }
};
} // namespace fm
