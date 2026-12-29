#pragma once
#include <cstdint>
struct ExitGesture {
    uint64_t secondBy = 0, exitBy = 0;
    bool playing = false;
    bool doubleTapMode = false;

    // The car may cut power while the player is climbing out. Only a live
    // different station cancels the gesture, not a transient unknown hash.
    static bool tuned_away(bool seated, bool customLive, bool radioOn,
                           uint32_t station, uint32_t custom) {
        return seated && !customLive && radioOn && station && station != 0xffffffffu && station != custom;
    }

    // tap is a rising edge, never the held Y state. While awaiting a second
    // tap, keep existing audio continuous even if the player is already out.
    bool update(uint64_t now, bool tap, bool seated, bool newCar, bool eligible, bool doubleTap = false) {
        if (newCar || doubleTapMode != doubleTap) *this = {};
        doubleTapMode = doubleTap;
        if (now > secondBy) secondBy = 0;
        if (now > exitBy) exitBy = 0;
        if (tap && doubleTap && secondBy) {
            secondBy = 0;
            exitBy = now + 3000;
        } else if (tap && eligible) {
            if (!doubleTap) exitBy = now + 3000;
            else if (!exitBy && !playing) secondBy = now + 550;
        }
        if (!seated && (exitBy || (!doubleTap && eligible))) playing = true;
        return playing || secondBy != 0 || exitBy != 0;
    }
};
// Keep a virtual Custom selection; never force a game station change.
struct VehicleMusic {
    bool active = false;
    bool heardRadio = false;
    uint32_t initial = 0;
    void enter(bool enabled) {
        active = enabled;
        heardRadio = false;
        initial = 0;
    }
    bool follow(uint32_t station, bool on) {
        if (!active) return false;
        if (!on && heardRadio) return active = false;
        if (on && station && station != 0xffffffffu) {
            heardRadio = true;
            if (!initial) initial = station;
            if (station != initial) active = false;
        }
        return active;
    }
};
