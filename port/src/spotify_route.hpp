#pragma once
#include <cstdint>

namespace fm {
// The game clock stalls during the pause menu. Don't bill a menu, manual
// pause, reload or a change of vehicles against a parked listening session.
struct SpotifyParkingTimer {
    std::uint32_t last = 0, elapsed = 0;
    bool armed = false, counting = false;
    int setting = 0;
    float update(std::uint32_t clock, bool parked, bool running, int seconds) {
        if (!parked || seconds <= 0) { *this={}; return 1.f; }
        if (!armed || setting!=seconds || clock < last) {
            armed=true; elapsed=0; counting=false; setting=seconds;
        }
        const std::uint32_t limit=std::uint32_t(seconds)*1000u;
        if (counting && running && elapsed<limit) {
            const auto delta=clock-last;
            elapsed = delta >= limit-elapsed ? limit : elapsed+delta;
        }
        last=clock;
        counting=running;
        const auto left=limit-elapsed;
        if (left>=500) return 1.f;
        const float t=float(left)/500.f;
        return t*t*(3.f-2.f*t);
    }
    static bool retain(bool follow, bool keep_outside, bool same_seat, bool was_custom,
                       bool radio_on, bool engine_on) {
        return !follow && !keep_outside && same_seat && was_custom && !radio_on && !engine_on;
    }
};
// A virtual Spotify selection is not a Custom station in the game engine.
// Keep Direct available until there is a powered, tuned radio for the game feed.
// Never request a game retune on the player's behalf.
struct SpotifyPower {
    // Read-only. Never force a car to tune Custom or take over a stock station.
    static bool selected(bool follow, bool game_sound, bool powered, bool custom, bool requested) {
        return follow ? (game_sound && powered && custom) : requested;
    }
    static bool outside(bool follow, bool powered_custom, bool keep) {
        return follow ? powered_custom : keep;
    }
    static bool allow_play(bool follow, bool play, bool feed_possible, bool failed) {
        return play && (!follow || (feed_possible && !failed));
    }
};
struct SpotifyRoute {
    enum Kind { idle, direct, native, bridge, fallback, unavailable };
    Kind kind = idle;
    bool force_direct() const { return kind == bridge; }
    bool local_audio() const { return kind == direct || kind == bridge || kind == fallback; }
    // A single Y can cut radio power before the player leaves the seat.
    // Keep the native feed until the second tap confirms outside playback.
    SpotifyRoute during_exit(Kind previous, bool waiting_for_tap) const {
        if (waiting_for_tap && previous == native && kind == bridge) return {native};
        return *this;
    }
    const char* label() const {
        switch (kind) {
        case native: return "Custom game audio requested";
        case unavailable: return "waiting for game audio (follow car radio power)";
        case direct: return "Direct";
        case bridge: return "vehicle radio off or another station";
        case fallback: return "Direct (capture or game feed unavailable)";
        default: return "idle";
        }
    }
    static SpotifyRoute choose(bool spotify, bool using_game, bool seated, bool selected,
                               bool radio_custom, bool parked, bool parked_custom, bool failed, bool follow=false) {
        if (!spotify) return {};
        if (follow) {
            if (!using_game || failed) return {unavailable};
            if ((seated && (!selected || !radio_custom)) || (!seated && parked && !parked_custom)) return {};
            return {native};
        }
        if (!using_game) return {direct};
        if ((seated && selected && !radio_custom) || (!seated && parked && !parked_custom))
            return {bridge};
        return {failed ? fallback : native};
    }
};
// Only claim an initial vehicle entry once per playback session, never a
// stopped car mid-song or a desktop-only player. Don't leave a failing
// local endpoint retrying on every tick or silence Spotify indefinitely.
struct SpotifyCabinStart {
    bool fresh = true, pending = false;
    std::uint64_t began = 0;
    bool update(std::uint64_t now, bool powered_off, bool seated, bool possible) {
        if (fresh) {
            fresh=false;
            pending=powered_off && seated && possible;
            began=now;
        }
        if(!powered_off || !seated || !possible || now-began>=2500) pending=false;
        return pending;
    }
    void finish(){pending=false;}
};
// A powered-off vehicle needs a local sink. Only continue an already
// healthy native stream. Never start capturing a Direct session just to
// get a parked effect. A failed attempt falls back once, not every tick.
struct SpotifyHandoff {
    enum Action { idle, start, keep, resume, stop };
    bool attempted = false;
    std::uint64_t returning = 0;

    Action update(std::uint64_t now, bool bridge, bool eligible, bool playing_buffer,
                  std::uint64_t signal_ms, bool reader) {
        if (!bridge) attempted = false;
        if (bridge || !playing_buffer || !eligible) returning = 0;
        if (!eligible) return playing_buffer ? stop : idle;
        if (bridge) {
            if (playing_buffer) return keep;
            if (attempted) return idle;
            attempted = true;
            return signal_ms && signal_ms <= now && now - signal_ms <= 1500 ? start : idle;
        }
        if (!playing_buffer) return idle;
        // Wait for a fresh decoder packet, not a stale read from before
        // the radio came back on. Keep playing locally until it is ready.
        if (!returning) returning = now;
        return now - returning >= 90 && reader ? resume : keep;
    }
};
} // namespace fm
