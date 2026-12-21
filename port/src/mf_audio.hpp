// mf_audio.hpp  --  MP4 / M4A / AAC / WMA audio, decoded to native-rate signed-16 PCM.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace fm {

class MfAudioFile {
public:
    MfAudioFile();
    ~MfAudioFile();
    MfAudioFile(const MfAudioFile&) = delete;
    MfAudioFile& operator=(const MfAudioFile&) = delete;

    bool open(const std::wstring& path);   // false: not a file FFmpeg can decode
    unsigned channels() const;
    unsigned rate() const;
    uint64_t length() const;               // frames, 0 = unknown
    // Interleaved 16-bit frames; 0 = end of the song (or an error).
    size_t read(int16_t* out, size_t frames);
    bool seek(uint64_t frame);             // to the exact frame

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::wstring path_;
    bool fill();
    bool restart(uint64_t frame);
};

} // namespace fm
