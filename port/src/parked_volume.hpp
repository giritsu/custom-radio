#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
namespace fm {
// Only the Spotify car source gets this extra taper. Keep the original
// near-field level, then gradually reduce the sound to zero with zero
// slope at the boundary, before dropping the parked-car source.
inline float parked_spotify_gain(float distance, float range, float near_level, bool game_distance = false) {
    if (!std::isfinite(distance) || !std::isfinite(range) || !std::isfinite(near_level))
        return 0.f;
    constexpr float near_m = 1.5f;
    const float r = std::clamp(range, 5.f, 100.f);
    if (distance >= r) return 0.f;
    const float d = (std::max)(near_m, distance);
    const float t = (d - near_m) / (r - near_m);
    const float taper = (1.f - t) * (1.f - t * t);
    // The game already applies distance and direction to a real radio.
    // Keep only the range envelope there. Direct needs the distance law too.
    return std::clamp(near_level, 0.f, 1.f) * (game_distance ? 1.f : near_m / d) * taper;
}

// The local speaker bypasses the game's vehicle attenuation. At power loss
// the character is still seated, so no "outside" sample exists yet. Use
// the quiet end of the door curve from the very first frame. Once outside,
// use the real door and distance measurements, without applying either twice.
struct SpotifySpeakerLevel {
    float value = -1.f;
    uint64_t last = 0;
    static float bounded(float v) { return std::isfinite(v) ? std::clamp(v,0.f,1.f) : 0.f; }
    static float outside(bool measured, float near_level, int muffle, float distance,
                         float door, float speech) {
        const float limit=bounded(near_level);
        const float closed=1.f-std::clamp(muffle,0,80)*.01f;
        const float at_car=measured ? (std::min)(limit,bounded(distance))*bounded(door) : limit*closed;
        return at_car*bounded(speech);
    }
    // Increases from a door opening or a delayed car update are gradual.
    // Drops (speech, distance and the configured range limit) still apply immediately.
    float follow(float requested, uint64_t now) {
        const float target=bounded(requested);
        const auto elapsed=now>=last ? (std::min)(uint64_t(50),now-last) : 0;
        last=now;
        value=value<0.f ? target : (std::min)(target, value + float(elapsed)*.0006f);
        return value;
    }
};
} // namespace fm
