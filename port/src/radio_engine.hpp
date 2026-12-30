// radio_engine.hpp  --  GTA6 Custom Radio: audio side (no game code here).
//
// Owns one worker thread that decodes the current station and feeds it to the
// platform audio sink. The game thread only sends commands through the
// thread-safe methods below; nothing here touches game memory.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_dsp.hpp"
#include "spatial_dsp.hpp"
#include "youtube.hpp"

namespace fm {

using LogFn = void (*)(const char* fmt, ...);

struct Station {
    std::wstring name;   // shown in the log
    std::string  url;    // empty = local music station
    bool youtube = false;   // url is a YouTube / YouTube Music link (songs come from set_tracks)
    bool live_ffmpeg = false; // an internet radio stream from streams.txt, decoded live by ffmpeg (#95/#112)
    int  media = 0;         // 1 = Spotify, 2 = Apple Music, 3 = TIDAL, 4 = Media app: an app steered through MPRIS
    bool local_station = false;         // a station folder with its own local songs
    std::vector<std::wstring> local_files;
    int volume = -1;                    // -1 = inherit the global volume
    int shuffle = -1;                   // -1 = inherit the global shuffle
};

struct NowPlaying {
    std::string text;     // "Artist - Title" (or the title / file name / stream title alone)
    std::string title;    // song title alone
    std::string artist;   // empty when the file has no artist tag
    double pos_s = 0, len_s = 0;   // position / length of the current song in seconds (0 = unknown)
    std::wstring file;    // the file the sound comes from (empty for streams and streaming apps)
    std::shared_ptr<const std::vector<uint8_t>> art;   // encoded cover picture from the streaming app, if any
};

struct TrackEntry {
    int index = 0;
    std::string title;
    std::string artist;
    double duration = 0.0;
};

struct TrackListSnapshot {
    int station = -1;
    int current_index = -1;
    uint32_t total = 0;
    bool media_app = false;
    bool stream = false;
    bool loading = false;
    std::vector<TrackEntry> tracks;
};

class RadioEngine {
public:
    void start(LogFn log, std::vector<Station> stations, std::vector<std::wstring> local_files,
               bool shuffle, int volume, int start_station);
    void stop();

    // Commands (any thread).
    void set_playing(bool playing);   // false = paused (device paused, stream dropped after a while)
    // Desktop media apps must stop as soon as the player tunes away. A distant car/world radio
    // still actively reading Custom's stream keeps them going; a stale 'heard' holdover (up to
    // 3.5 s after the last read) must not leave a desktop app playing on tune-away.
    void set_media_active(bool on) { media_active_.store(on, std::memory_order_relaxed); }
    // Merely loading a saved source or hearing a distant car is not a player request.
    bool request_media() {
        const int i=station_.load();
        if(!is_spotify(i))return false;
        requested_media_=i;
        return true;
    }
    bool media_requested(int index) const { return index>=0 && requested_media_.load()==index; }
    bool select_station(int index); // restore a previously saved, now available source
    void next_station();
    void prev_station();
    void next_track();                // local music: next file; stream: next station
    void prev_track();                // local music: previous file (restart if >3 s in); stream: previous station
    void change_volume(int delta);
    void set_gain(float g) { gain_ = g; }
    // true: the music goes to the game's sound engine (game_audio.cpp) and this engine's own output is silent.
    void set_game_feed(bool on) { game_feed_ = on; }   // extra 0..1 factor (e.g. distance to the car), smoothed
    // An ad/news break holds the player at the end of the current song (and pauses Spotify) while
    // the game plays its own advert or news bulletin (#106). Cleared when the break is over.
    void set_ad_hold(bool on) { ad_hold_.store(on, std::memory_order_relaxed); }
    // Real parked Spotify speaker (#124): play the captured Spotify ring through the local spatial
    // output while the car is parked. The game's own readers of the ring are muted by game_audio.
    void set_parked_speaker(bool on) { parked_speaker_.store(on, std::memory_order_relaxed); }
    bool parked_speaker_active() const { return parked_speaker_.load(std::memory_order_relaxed); }
    // Spotify speech/call/cutscene ducking factor (1 = normal, 0 = silent), applied only to Spotify.
    void set_spotify_dialogue_gain(float gain) {
        spotify_dialogue_.store(std::clamp(gain, 0.0f, 1.0f), std::memory_order_relaxed);
    }
    // Where the sound comes from, for playback heard from outside (see spatial_dsp.hpp); smoothed.
    void set_spatial(const SpatialParams& p) { std::lock_guard<std::mutex> lk(spatial_mx_); spatial_ = p; }
    void seek_by(int ms);             // scrub the current song (local files); negative = back
    void set_shuffle(bool on);
    void set_crossfade_ms(int ms) { crossfade_ms_.store(std::clamp(ms, 0, 8000), std::memory_order_relaxed); }
    void set_eq_preset(int preset) { eq_preset_.store(std::clamp(preset, 0, 4), std::memory_order_relaxed); }
    TrackListSnapshot track_list(bool include_tracks = true) const;
    bool jump_to_track(int station, int index);
    // Repeat (issue #57): the song playing now is marked to play again, repeat_count times (0 = until
    // the mark is taken off). Changing the song or the source takes it off; so does using it up.
    void set_repeat(bool on) { repeat_left_ = repeat_count_.load(); repeat_ = on; }
    void set_repeat_count(int n) { repeat_count_ = n < 0 ? 0 : n; repeat_left_ = repeat_count_.load(); }
    bool repeat() const { return repeat_; }
    // Radio clock: while Custom isn't heard but the game runs on (another station, out of the car,
    // radio off), its music "keeps playing"; coming back skips ahead by that time, across songs.
    void set_radio_clock(bool on) { clock_on_ = on; }
    // false while the time shouldn't count: paused by you, the pause menu, the game in the background.
    void set_clock_running(bool on) { clock_running_ = on; }
    void heartbeat();                 // called every game tick; audio pauses if ticks stop (game paused)
    void set_tracks(int station, std::vector<YtTrack> tracks);   // a YouTube station's songs (any thread)
    int track_list_state(int station); // 0 checking, 1 ready, 2 failed
    // A new list of local music files (any thread): new songs join the play order at random places among
    // the ones not played yet, removed ones drop out, the song playing goes on.
    void set_files(std::vector<std::wstring> files);
    // Remember song position (#94): the song to start a source on, and where in it. Used once, on that source.
    void set_resume(int station, std::wstring song, double pos_s) {
        std::lock_guard<std::mutex> lk(resume_mu_);
        resume_station_ = station; resume_song_ = std::move(song); resume_pos_ = pos_s;
    }
    // The song playing now (its file, or its YouTube / server id) and where in it. False for streams and apps.
    bool now_song(int& station, std::wstring& song, double& pos_s) const {
        std::lock_guard<std::mutex> lk(resume_mu_);
        if (cur_song_.empty() || cur_station_ < 0) return false;
        const unsigned rate = np_rate_.load();
        station = cur_station_; song = cur_song_; pos_s = rate ? (double)np_pos_.load() / rate : 0.0;
        return true;
    }

    int          volume() const { return volume_.load(); }
    // Per-station settings (separate stations): -1 inherits the global value.
    void set_station_settings(int station, int volume, int shuffle);
    int          station_index() const { return station_.load(); }
    bool         media_source(int i) const { return is_spotify(i); }   // Spotify, Apple Music or TIDAL
    size_t       station_count() const { return (size_t)count(); }
    // Adds a music source while running (any thread; e.g. a YouTube link added in game). Returns its
    // index, or -1 when the list is full (kMaxStations).
    int          add_station(Station s);
    static constexpr int kMaxLibraryStations=156, kMaxStations=kMaxLibraryStations+4; // Spotify, Apple Music, TIDAL and Media app each have a slot
    std::wstring station_name(int i) const;
    // Rename an existing source (youtube.txt names): safe while the worker runs.
    bool         set_station_name(int i, std::wstring name);
    std::string  station_url(int i) const { return (i >= 0 && i < count()) ? stations_[i].url : std::string(); }
    // Takes a source off Custom (or puts it back), e.g. a link removed from youtube.txt while the game
    // runs. Its place stays (indices don't move); switching sources skips it. Taking off the source that
    // plays moves to the next one.
    void         set_station_off(int i, bool off);
    bool         station_off(int i) const { return i >= 0 && i < kMaxStations && off_[i].load(); }
    int          visible_count() const;          // sources on Custom (not taken off)
    int          visible_pos(int i) const;       // its place among them, from 0

    // Now playing, from the file's tags (or the file name / stream title).
    // now_playing_seq() changes every time it changes, so callers can poll cheaply.
    NowPlaying   now_playing() const;
    void         now_timing(double& pos_s, double& len_s) const {
        if (const unsigned r = np_rate_.load()) {
            pos_s = std::max(0.0, (double)np_pos_.load() / r - 0.3);
            len_s = (double)np_len_.load() / r;
        } else {
            pos_s = 0.0;
            len_s = 0.0;
        }
    }
    unsigned     now_playing_seq() const { return title_seq_.load(); }

private:
    void worker();
    void publish_title(const std::string& text, const std::string& song, const std::string& artist,
                       const std::wstring& file = {}, std::shared_ptr<const std::vector<uint8_t>> art = {});

    mutable std::mutex title_mx_;
    NowPlaying np_;
    std::atomic<unsigned> title_seq_{0};

    LogFn log_ = nullptr;
    // Room for kMaxStations is reserved at start, so adding one never moves the others: readers on
    // other threads use count() and the entries below it, which never change once counted.
    std::vector<Station> stations_;
    std::atomic<int> nst_{0};
    std::mutex add_mu_;
    mutable std::mutex name_mu_;
    int count() const { return nst_.load(std::memory_order_acquire); }
    std::vector<std::wstring> files_;        // worker thread only (after start)
    mutable std::mutex files_mu_;
    std::vector<std::wstring> new_files_;    // from set_files, picked up by the worker
    std::vector<TrackEntry> local_tracks_;   // snapshot for Track Picker UI, protected by files_mu_
    std::atomic<bool> files_new_{false};
    mutable std::mutex yt_mu_;
    using Playlist = std::shared_ptr<const std::vector<YtTrack>>;
    std::vector<Playlist> yt_;   // immutable per-station snapshots; null = loading, empty = failed
    std::atomic<bool> shuffle_{true};
    std::array<std::atomic<int>, kMaxStations> station_volume_{};
    std::array<std::atomic<int>, kMaxStations> station_shuffle_{};
    std::atomic<int> crossfade_ms_{0};
    std::atomic<int> eq_preset_{0};
    std::atomic<int> cur_track_index_{-1};
    std::mutex jump_mu_;
    int jump_station_ = -1;
    int jump_index_ = -1;
    std::atomic<bool> repeat_{false};
    std::atomic<int> repeat_count_{1}, repeat_left_{1};
    std::atomic<bool> clock_on_{false};
    std::atomic<bool> clock_running_{false};
    std::atomic<bool> reshuffle_req_{false};

    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<int> requested_media_{-1};
    std::atomic<bool> playing_{false};
    std::atomic<bool> media_active_{true};
    std::atomic<int>  volume_{90};
    std::atomic<float> gain_{1.0f};
    std::atomic<bool> game_feed_{false};
    std::atomic<bool> ad_hold_{false};
    std::atomic<bool> parked_speaker_{false};
    std::atomic<float> spotify_dialogue_{1.0f};
    mutable std::mutex spatial_mx_;
    SpatialParams spatial_{};
    SpatialParams spatial() const { std::lock_guard<std::mutex> lk(spatial_mx_); return spatial_; }
    std::atomic<int>  station_{0};
    std::array<std::atomic<bool>, kMaxStations> off_{};
    std::atomic<int>  station_gen_{0};   // bumped on station change / skip
    std::atomic<unsigned long long> hb_ms_{0};
    std::atomic<int>  track_cmd_{0};
    std::atomic<int>  seek_ms_{0};     // 0 = next file, 2 = previous file
    std::atomic<unsigned long long> np_pos_{0}, np_len_{0};   // frames
    std::atomic<unsigned> np_rate_{0};
    mutable std::mutex resume_mu_;
    int resume_station_ = -1;
    std::wstring resume_song_;
    double resume_pos_ = 0;
    int cur_station_ = -1;
    std::wstring cur_song_;
    const std::vector<std::wstring>& local_list(int station) const
    {
        if (station >= 0 && station < count() && stations_[station].local_station)
            return stations_[station].local_files;
        return files_;
    }
    int shuffle_for(int station) const
    {
        if (station >= 0 && station < count() && station_shuffle_[station].load(std::memory_order_relaxed) >= 0)
            return station_shuffle_[station].load(std::memory_order_relaxed);
        return shuffle_.load(std::memory_order_relaxed) ? 1 : 0;
    }
    int volume_for(int station) const
    {
        if (station >= 0 && station < count() && station_volume_[station].load(std::memory_order_relaxed) >= 0)
            return station_volume_[station].load(std::memory_order_relaxed);
        return volume_.load(std::memory_order_relaxed);
    }
    bool is_stream(int i) const { return i >= 0 && i < count() && !stations_[i].url.empty() && !stations_[i].youtube; }
    bool is_spotify(int i) const { return i >= 0 && i < count() && stations_[i].media != 0; }
};

} // namespace fm
