#pragma once
#include <cstddef>
#include <cstdint>
struct RadioEntity { std::uint64_t lo, hi; };
struct NativeBlock {
    void* context;
    std::uint64_t base;
    std::uint64_t (*native)(void*, std::uint64_t, const std::uint64_t*, std::size_t, std::uint64_t*);
    std::uint64_t (*call)(void*, std::uint64_t, const std::uint64_t*, std::size_t, std::uint64_t*);
    bool (*read)(void*, std::uint64_t, void*, std::size_t);
    bool (*write)(void*, std::uint64_t, const void*, std::size_t);
    void (*log)(void*, const char*, std::size_t);
    // Optional extensions. resolve returns a native hash, or zero if unknown.
    // objects copies live title radio handles and returns the number copied (<= capacity).
    std::uint64_t (*resolve)(void*, const char*, std::size_t);
    std::size_t (*objects)(void*, RadioEntity*, std::size_t);
};
struct RadioSource {
    std::uint32_t valid, selected, powered, interior;
    std::uint64_t entity_lo, entity_hi;
    float x,y,z;
    float gain;
    std::uint32_t kind; // 1 = car heard from outside, 2 = world speaker/boombox
    std::uint32_t no_radio_vehicle; // 1 = bicycle or vehicle with no radio of its own
    std::uint32_t station_index; // 0 = Custom, 1.. = extra stations on the wheel
};
struct RadioTrack {
    const char* title;
    const char* artist;
    const char* label;
    const char* cover_base64;
};
extern "C" {
void* radio_controller_create();
void radio_controller_tick(void*, const NativeBlock*, RadioSource*, const RadioTrack*);
void radio_controller_destroy(void*);
// Live clone addresses for the host's station-settings hook; zero before registration.
std::uint64_t radio_controller_station(void*);
std::uint64_t radio_controller_settings(void*);
void radio_controller_set_stations(void*, const std::uint32_t* hashes, const std::uint8_t* visible, std::size_t count);
// Per-extra world genre names (empty = inherit Custom's world_genre); names[i] belongs to station hash i+1.
void radio_controller_set_station_genres(void*, const char* const* names, std::size_t count);
std::size_t radio_controller_station_count(void*);
void radio_controller_station_entry(void*, std::size_t index, std::uint32_t* hash,
                                    std::uint64_t* station, std::uint64_t* settings);
}
