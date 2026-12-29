// game_audio.hpp  --  Custom heard through the game's own sound engine.
//
// With the copied station's songs kept (silence_clone=0), the game plays real songs on Custom: in the
// car, from portable speakers, anywhere. The game decodes every song through the Xbox audio chip's
// interface (xapu.dll, emulated by the runner): XApuEnqueueCommand(PROCESS) turns one Opus packet into
// 20 ms of PCM in the game's buffer, and XApuDequeueResult hands the finished result back. Some runners
// (vodka, LARP_AUDIO_ASYNC) decode on their own threads after the enqueue returns, so this module
// fingerprints each packet at enqueue time and changes the decoded sound only when the game dequeues it,
// which works whether the runner decodes synchronously or not. A stream whose packets
// belong to the song Custom is playing right now (found by packet fingerprints, research index
// custom-index.lsix, and the song's length, which the game reports per station) gets your music written
// over the decoded sound, before the game places it in the world. Distance, direction, walls, rooms and the
// car's own sound then come from the game, exactly as for its stations.
#pragma once

#include "radio_engine.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace fm {

// Loads the fingerprint index and wraps the decoder import. False (and logs why) if it can't.
bool game_audio_install(LogFn log, const std::wstring& index_path, uint64_t base);
void game_audio_uninstall();
bool game_audio_installed();

// The stations whose current song length is checked (Custom's song must not match any of them).
size_t game_audio_station_count();
uint32_t game_audio_station_hash(size_t i);
// Song lengths in seconds (0 = none), from AUDIO::_GET_CURRENT_TRACK_DURATION, every game tick.
void game_audio_set_lengths(float custom, const float* stations, size_t n);
// Extra wheel stations (separate stations) each play their own hidden song: their current lengths.
void game_audio_set_custom_lengths(float custom, const float* extra, size_t n);
// Time left in Custom's hidden song (AUDIO::_GET_CURRENT_TRACK_TIME_REMAINING), every game tick.
void game_audio_set_custom_left(float seconds);
// Long show: the station whose show is Custom's hidden track (0 = none), so the show starting again is held too.
void game_audio_set_long_show(uint32_t station_hash);

// Your music, from the radio engine's worker: interleaved stereo at `rate`, already at its volume.
void game_feed_push(const int16_t* stereo, size_t frames, unsigned rate, float gain);
// Extra loudness for everything fed to the game (dB), with a soft limiter so peaks don't clip.
void game_feed_set_boost_db(float db);
// Song change / skip: streams drop what they have not played yet and go straight to the new audio.
void game_feed_flush();
// How much of your music (frames at 48 kHz) the game has left to read on the stream that reads
// furthest ahead; -1 when no stream of the game plays Custom right now.
long long game_feed_depth();
// Music buffered past where the game last read it, while that was under 10 s ago; -1 otherwise. Between
// two of the game's streams (it switched Custom's song) the player holds at this, so nothing is skipped.
long long game_feed_hand_depth();
// The feed is a live source (Spotify recorded as it plays): the game reads it further behind.
void game_feed_set_live(bool on);
// How loud the next moment of your music on Custom is against the 3 s before it: 0 = silent, 1 = the same.
float game_feed_ahead();
// Custom's hidden song was just made to jump: its new stream stays silent until it is recognized.
void game_audio_song_sent();
// Custom is heard right now (your car on Custom, or a speaker near you): its DJ voice is silenced.
void game_audio_set_custom_playing(bool on);
// True if a Custom stream got your music within the last `ms` milliseconds.
bool game_audio_custom_heard(unsigned ms);
// Real parked Spotify speaker: take over the live ring at the game's last read cursor (the
// game's readers of our music are muted while it is active), read 48 kHz stereo floats for the
// local spatial output, then hand the ring back to the game (resume = continue from that cursor).
bool game_feed_begin_parked(unsigned* depth_frames);
size_t game_feed_read_parked(float* stereo, size_t frames);
void game_feed_end_parked(bool resume);

// For the log: streams replaced and packets of Custom's song that went through unchanged.
void game_audio_stats(long long* replaced, long long* missed);

// Beat and calm/wild part of the music written into the feed, for club lights and dancers (#146).
// C linkage: world_mix.rs / beat_lights.rs calls these from the title's player hooks.
extern "C" int game_feed_beat_now(float* bpm, float* next, int* bar);
extern "C" int game_feed_part_now();
extern "C" void game_feed_new_song();

} // namespace fm
