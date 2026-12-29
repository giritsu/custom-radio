// beat_gate.hpp  --  the game's "does this song have a beat?" check, with room for your music.
// No game or Windows code in here, so tests/beat_track_test.cpp can run it.
//
// Dancers don't only ask for the beat (game+4AEFE0): five checks read the track player's own fields and call a tiny
// function (game+4AF040) with the number of beat marks stored with the song and its tempo. It says yes with marks and
// a tempo of at most 220. Your music has no marks, so nobody was allowed to dance to it. The replacement also says yes
// without marks when the tempo is 30 to 220: only real_station.cpp writes a tempo into a player without marks.
#pragma once
#include <cstddef>
#include <cstdint>

namespace fm {

// bool(uint32_t marks, float tempo), touching only rax, rcx and xmm0 as the game's own.
inline constexpr uint8_t kBeatGateCode[44] = {
    0xC5, 0xFA, 0x10, 0x05, 0x1C, 0x00, 0x00, 0x00,   // vmovss xmm0, [220]
    0xC5, 0xF8, 0x2E, 0xC1,                           // vucomiss xmm0, xmm1
    0x0F, 0x93, 0xC0,                                 // setae al
    0x85, 0xC9,                                       // test ecx, ecx
    0x75, 0x0D,                                       // jne done
    0xC5, 0xF8, 0x2E, 0x0D, 0x0D, 0x00, 0x00, 0x00,   // vucomiss xmm1, [30]
    0x0F, 0x93, 0xC1,                                 // setae cl
    0x20, 0xC8,                                       // and al, cl
    0xC3,                                             // done: ret
    0xCC, 0xCC, 0xCC,
    0x00, 0x00, 0x5C, 0x43,                           // 220.0f
    0x00, 0x00, 0xF0, 0x41,                           // 30.0f
};

// What the game's function looks like (its first instruction reads the 220 from elsewhere, so bytes 4-7 are left out).
inline constexpr uint8_t kBeatGateGame[23] = {0xC5, 0xFA, 0x10, 0x05, 0, 0, 0, 0, 0x85, 0xC9, 0x0F, 0x95, 0xC1,
                                              0xC5, 0xF8, 0x2E, 0xC1, 0x0F, 0x93, 0xC0, 0x20, 0xC8, 0xC3};
inline bool beat_gate_matches(const uint8_t* at)
{
    for (size_t i = 0; i < sizeof kBeatGateGame; ++i)
        if ((i < 4 || i > 7) && at[i] != kBeatGateGame[i]) return false;
    return true;
}

} // namespace fm
