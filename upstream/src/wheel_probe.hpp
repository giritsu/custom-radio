#pragma once

#include "radio_engine.hpp"

#include <cstdint>
#include <vector>

namespace fm {

struct ProbeInput {
    uint32_t cur_hash = 0;               // AUDIO::_GET_PLAYER_RADIO_STATION_HASH
    int32_t cur_index = -1;              // AUDIO::GET_PLAYER_RADIO_STATION_INDEX
    bool radio_on = false;               // AUDIO::_GET_LOCAL_PLAYER_RADIO_IS_ON
    int32_t unlocked = 0;                // AUDIO::GET_NUM_UNLOCKED_RADIO_STATIONS
    std::vector<uint32_t> hashes;        // AUDIO::GET_RADIO_STATION_NAME(0..unlocked-1)
};

// Game image base (found by signature), or nullptr.
uint8_t* find_game_base();

// Quick-select is shared by multiple menus. Visibility alone never identifies
// the radio. A missing or unrecognized HUD is not a close notification.
enum class WheelHud : uint8_t { unknown, hidden, shown };
// Reuse the guarded component lookup; missing entries return unknown.
WheelHud hud_component(uint32_t component);
WheelHud quick_select_hud();
bool pause_hud_visible();

// Read-only: logs where the PS5 radio-wheel fields live in the PC build.
void run_wheel_probe(const ProbeInput& in, LogFn log);
// Searches the current station (and what it points to) for the given label hashes.
void locate_station_hashes(LogFn log, const std::vector<uint32_t>& hashes);

} // namespace fm
