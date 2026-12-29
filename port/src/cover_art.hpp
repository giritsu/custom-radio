// cover_art.hpp  --  the playing song's cover art for the "Now playing" card.
//
// One worker thread reads and decodes the picture once per song: the encoded image the MPRIS app
// publishes, a cover.jpg / folder.png next to a local song, or embedded pictures in MP3, FLAC,
// MP4, Vorbis and Opus tags (decoded through GdkPixbuf).
// The game tick only hands over the song and asks for its picture; it never waits on a read.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fm {

using LogFn = void (*)(const char* fmt, ...);

struct CoverImage {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;      // w * h * 4, straight alpha, rows top to bottom
    std::vector<uint8_t> encoded;   // pre-encoded JPEG/PNG prepared on the CoverArt worker thread
    uint64_t content_hash = 0;      // non-zero content hash for deduplicating identical album covers
};

class CoverArt {
public:
    void start(LogFn log);
    void stop();
    // Where YouTube thumbnails are cached (cache/covers, shared with the cover library).
    void set_covers_dir(const std::wstring& dir) { covers_dir_ = dir; }

    // The song now playing: key changes with every song (and when a player's picture turns up);
    // file = the song's file (empty for streaming apps); art = the encoded picture the player
    // published, if any; youtube = a YouTube song's video id (its thumbnail when the file has no
    // picture of its own, #171). Returns the picture once it has been loaded: null while loading,
    // and for a song that has none.
    std::shared_ptr<const CoverImage> tick(const std::string& key, const std::wstring& file,
                                            const std::shared_ptr<const std::vector<uint8_t>>& art,
                                            const std::string& what = {}, bool* ready = nullptr,
                                            const std::string& youtube = {});

private:
    struct Request {
        std::string key;
        std::wstring file;
        std::shared_ptr<const std::vector<uint8_t>> art;
        std::string what;   // the song, for the log
        std::string youtube;   // a YouTube song's id: its video's thumbnail when the file has no picture
    };
    void worker();
    bool load(const Request& r, std::shared_ptr<const CoverImage>& out);
    bool youtube_picture(const std::string& id, std::shared_ptr<const CoverImage>& out);

    LogFn log_ = nullptr;
    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::wstring covers_dir_;
    std::atomic<bool> quitting_{false};
    bool quit_ = false, pending_ = false, in_flight_ = false;
    Request want_;
    std::string want_key_;
    std::shared_ptr<const CoverImage> image_;   // the picture for done_key_ (null = the song has none)
    std::string done_key_;
    std::unordered_map<std::string, std::shared_ptr<const CoverImage>> mem_;
};

// A picture cut to its middle square (tall = the share of its height the picture fills, for
// YouTube's letterboxed thumbnails: 0.75) and scaled to side x side as RGBA, rows top to bottom.
// Needs GdkPixbuf; false without it.
bool cover_square(const std::vector<uint8_t>& picture, int side, float tall, std::vector<uint8_t>& rgba);
bool cover_square_file(const std::wstring& file, int side, float tall, std::vector<uint8_t>& rgba);
// The cover of a local song (its folder's cover.jpg / folder.png, or the picture in its tags),
// cut to side x side as RGBA. folder_first picks the folder picture when both exist.
bool song_cover_square(const std::wstring& song_file, int side, bool folder_first, std::vector<uint8_t>& rgba);
// RGBA (side x side) as a JPEG for the generated logo-from-songs.jpg (#171). Empty when JPEG
// encoding is not available (build without GdkPixbuf).
std::vector<uint8_t> encode_square_jpeg(const std::vector<uint8_t>& rgba, int side, int quality = 88);

} // namespace fm
