// Boundary probes only: the tests link the real RadioEngine. Player control and
// downloader threads are not started by these focused menu/input checks.
#include "../src/spotify.hpp"
#include "../src/youtube.hpp"
#include "../src/level.hpp"
#include "../src/spotify_capture.hpp"

namespace fm::test {
int next_calls = 0, previous_calls = 0, shuffle_calls = 0, seek_ms = 0;
bool last_shuffle = false;
bool provider_repeat = false;
int repeat_calls = 0;
}

namespace fm {
void spotify_next() { ++test::next_calls; }
void spotify_prev() { ++test::previous_calls; }
void spotify_seek_by(int ms) { test::seek_ms += ms; }
void spotify_set_shuffle(bool on) { ++test::shuffle_calls; test::last_shuffle = on; }
SpotifyState spotify_state() { SpotifyState state; state.repeat = test::provider_repeat; return state; }
void spotify_repeat(bool on, int) { test::provider_repeat = on; ++test::repeat_calls; }
void spotify_set_available(bool, bool, bool) {}
void spotify_set_preferences(const std::string&, bool) {}
void spotify_set_apple_preferences(const std::string&, bool) {}
void spotify_set_tidal_launch(bool) {}
void spotcap_set_boost_db(float) {}
void spotcap_set_apple_boost_db(float) {}
void level_configure(const LevelConfig&) {}
bool yt_started() { return false; }
void yt_add(const std::string&, std::function<void(std::vector<YtTrack>, std::string)>, bool) {}
void yt_set_cache_limit(int) {}
void yt_set_preload(int, int, int) {}
}
