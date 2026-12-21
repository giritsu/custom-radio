// level.hpp  --  even out how loud songs are (ReplayGain, issue #14).
//
// Each song gets a gain so it plays at about the same loudness (level_target, in LUFS):
//   1. its ReplayGain tag (album or track, see level_mode), when the file has one;
//   2. otherwise its measured loudness (loudness.hpp), kept in loudness.txt in the data folder.
// Songs without either are measured on a low-priority background thread: the playing song first, then
// the rest of the music folder and the downloaded YouTube songs. Spotify levels itself (spotify_capture).
#pragma once

#include <atomic>
#include <string>
#include <vector>

namespace fm {

using LogFn = void (*)(const char* fmt, ...);
struct TrackTags;

struct LevelConfig {
    bool on = true;
    float target = -12.0f;     // LUFS every song is brought to
    bool album = false;        // prefer REPLAYGAIN_ALBUM_GAIN (keeps an album's own loud and quiet songs)
    float max_boost = 12.0f;   // dB: quiet songs are never raised more than this
};

void level_start(LogFn log, const std::wstring& data_dir, const LevelConfig& cfg, std::vector<std::wstring> files);
// Songs added to the music folder while the game runs: measured in the background like the others.
void level_add_files(const std::vector<std::wstring>& files);
void level_stop();
// Publish without touching decoders/files. Each new song captures one coherent config, including
// future gain polls for that song, so edits do not jump the volume mid-track.
void level_configure(const LevelConfig& cfg);
LevelConfig level_track_config();

// Key of a song: "f:<path>" for a file, "yt:<id>" for a YouTube song.
std::string level_key_file(const std::wstring& path);
std::string level_key_youtube(const std::string& id);

// The gain for a song in dB, and a few words on where it comes from (for the log). False when it isn't
// known yet: the song is then measured before any other (call again later). tags may be null (YouTube).
bool level_gain(const LevelConfig& cfg, const std::string& key, const TrackTags* tags, float* db, std::string* why);

// YouTube songs known to the player: the downloaded ones are measured in the background.
void level_note_youtube(const std::vector<std::string>& ids);

// Provided by radio_engine.cpp (it has the decoders): decodes a song and measures it. False if it can't
// be read (or stop became true).
bool level_measure_song(const std::string& key, double* lufs, double* peak, const std::atomic<bool>& stop);

} // namespace fm
