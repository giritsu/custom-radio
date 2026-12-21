// mf_audio.hpp  --  MP4 / M4A / AAC music files, decoded by Windows' own Media Foundation (no game code).
//
// Windows decodes the audio (AAC, and whatever else it can play) to 16-bit PCM; the mod needs nothing extra.
// The calling thread must have COM initialized (CoInitializeEx). Windows "N" editions need the Media
// Feature Pack for this.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct IMFSourceReader;

namespace fm {

class MfAudioFile {
public:
    MfAudioFile() = default;
    ~MfAudioFile();
    MfAudioFile(const MfAudioFile&) = delete;
    MfAudioFile& operator=(const MfAudioFile&) = delete;

    bool open(const std::wstring& path);   // false: not a file Windows can decode
    unsigned channels() const { return channels_; }   // 1 or 2 (more is mixed down to 2)
    unsigned rate() const { return rate_; }
    uint64_t length() const { return length_; }       // frames, 0 = unknown
    // Interleaved 16-bit frames; 0 = end of the song (or an error).
    size_t read(int16_t* out, size_t frames);
    bool seek(uint64_t frame);                         // to the exact frame

private:
    bool fill();   // decodes the next piece into buf_
    IMFSourceReader* reader_ = nullptr;
    bool started_ = false;   // MFStartup done
    unsigned src_ch_ = 0;    // channels the decoder gives
    unsigned channels_ = 0, rate_ = 0;
    uint64_t length_ = 0;
    std::vector<int16_t> buf_;
    size_t buf_pos_ = 0;     // frames of buf_ already given out
    uint64_t skip_to_ = 0;   // after a seek: drop decoded frames before this one
    bool ended_ = false;
};

} // namespace fm
