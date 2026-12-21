// apple_uia.hpp  --  reads and steers the Apple Music app (Microsoft Store) through its window,
// using Windows' accessibility interface (UI Automation). The Apple Music app doesn't reliably
// give Windows' media controls its song info, so this reads what the app itself shows: the song
// line, the "Artist — Album" line, the play / pause button and the progress slider.
#pragma once

#include <string>

namespace fm {

using LogFn = void (*)(const char* fmt, ...);

struct AppleUiaState {
    bool window = false;     // the app's player bar was found
    bool has_song = false;
    bool playing = false;
    bool known_play = false; // the play / pause button gave a readable state
    std::wstring title, artist;
    double pos_s = 0, len_s = 0;
};

void apple_uia_init(LogFn log);
bool apple_uia_running();                 // AppleMusic.exe is running
bool apple_uia_poll(AppleUiaState& st);   // false = no player bar found
void apple_uia_play_pause();              // presses the play / pause button
void apple_uia_next();
void apple_uia_prev();
bool apple_uia_seek(double target_s, double len_s);
void apple_uia_reset();
// Moves the app's progress slider, searching all its windows (works without the player bar).
bool apple_uia_seek_any(double target_s, double len_s);
void apple_uia_tick();   // call often: lifts the focus lock a moment after a scrub                   // drop cached window elements

} // namespace fm
