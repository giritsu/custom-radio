#pragma once

#include "radio_engine.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace fm {

// The radio wheel's song title / artist lines for Custom (see song_hook.cpp).
bool song_hook_install(LogFn log);
// Don't confuse the plugin reading metadata with a wheel query by the game.
struct SongLookupScope {
    SongLookupScope();
    ~SongLookupScope();
    SongLookupScope(const SongLookupScope&)=delete;
};
// The vehicle whose radio is playing Custom right now (the 16-byte entity handle), or 0, 0 for none.
void song_hook_set_vehicle(uint64_t lo, uint64_t hi);
// GetTickCount64() of the last time a speaker's menu got Custom's song line (0 = never).
unsigned long long song_hook_last_radio_answer_ms();
// The vehicle the player sits in (0, 0 = none): its lines follow the radio's current station directly.
void song_hook_set_player_vehicle(uint64_t lo, uint64_t hi);
// Radios in the world (portable speakers) playing Custom: they get Custom's song lines too.
void song_hook_set_radios(const std::vector<std::pair<uint64_t, uint64_t>>& radios);
// Diagnostics for the tick: logs (once per change) which vehicles the wheel asked about.
void song_hook_report(LogFn log);
// GetTickCount64() of the last time the game was given Custom's song text (0 = never).
unsigned long long song_hook_last_answer_ms();
// GetTickCount64() of the last time the game asked for any station's song text (radio wheel open).
unsigned long long song_hook_last_call_ms();

} // namespace fm
