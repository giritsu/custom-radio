#pragma once

#include "radio_engine.hpp"

#include <cstdint>

namespace fm {

// Audio variable each volume slider feeds (1 - slider), by slider index (game+0x5DB890..).
inline constexpr uint32_t kSliderVars[6] = {0x98677822u, 0xC63CEFF9u, 0x57A4EA49u,
                                            0x7DB0F2DCu, 0x94502017u, 0x65BF3044u};

bool radio_volume_hook_install(LogFn log, uint32_t media_var);
// 0..1, multiplied on top of the game's Media slider for the radio.
void radio_volume_set(float factor);
// The game's volume sliders (raw values), for the log.
bool radio_volume_sliders(int out[6]);

} // namespace fm
