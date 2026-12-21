#pragma once

#include "../spatial_dsp.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>
#include <deque>

namespace fm::platform {

struct AudioOps {
    void* context;
    uint32_t (*open)(void*, uint32_t rate, uint16_t channels);
    size_t (*write)(void*, uint32_t stream, const float* interleaved, size_t samples);
    size_t (*queued)(void*, uint32_t stream);
    void (*flush)(void*, uint32_t stream);
    void (*volume)(void*, uint32_t stream, float gain);
    void (*close)(void*, uint32_t stream);
};

void install_audio_ops(const AudioOps* ops);
void remove_audio_ops(const AudioOps* ops);
const AudioOps* audio_ops();

// Native replacement for the engine's six-buffer waveOut output. The output
// budget and PCM/spatial processing remain those of the upstream engine.
class Output {
public:
    static constexpr int kBuffers = 6;
    ~Output();
    bool matches(unsigned channels, unsigned rate) const;
    bool open(unsigned channels, unsigned rate);
    void close();
    void pause();
    void resume();
    void flush();
    int16_t* acquire(int wait_ms, size_t* frames);
    void submit(size_t frames, int volume, float extra=1.0f, const SpatialParams& spatial={});
    void set_volume(float gain) { if (stream_) { volume_ = gain; apply_volume(); } }
private:
    struct Buffer { std::vector<int16_t> samples; bool queued = false; };
    const AudioOps* ops_{};
    uint32_t stream_ = 0;
    unsigned channels_ = 0, rate_ = 0;
    bool paused_ = false;
    float volume_ = 1.0f, last_extra_ = 1.0f;
    size_t frames_per_buffer_ = 0, pending_samples_ = 0;
    Buffer buffers_[kBuffers];
    Buffer* current_ = nullptr;
    std::deque<Buffer*> queued_;
    std::vector<float> converted_;
    SpatialDsp dsp_;
    void apply_volume();
    bool refresh_buffers();
    bool submit_pcm(const Buffer& buffer, size_t frames);
};

} // namespace fm::platform
