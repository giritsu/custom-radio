#include "audio_sink.hpp"
#include "base.hpp"
#include <algorithm>
#include <cmath>

namespace fm::platform {

namespace {
const AudioOps* hostOps = nullptr;
}

void install_audio_ops(const AudioOps* ops) { hostOps = ops; }
void remove_audio_ops(const AudioOps* ops) { if (hostOps == ops) hostOps = nullptr; }
const AudioOps* audio_ops() { return hostOps; }

Output::~Output() { close(); }

bool Output::matches(unsigned channels, unsigned rate) const
{
    return stream_ && channels == channels_ && rate == rate_;
}

bool Output::open(unsigned channels, unsigned rate)
{
    close();
    if ((channels != 1 && channels != 2) || !rate) return false;
    ops_ = audio_ops();
    if (!ops_ || !ops_->open || !ops_->write || !ops_->queued ||
        !ops_->flush || !ops_->close || !ops_->volume) return false;
    stream_ = ops_->open(ops_->context, rate, static_cast<std::uint16_t>(channels));
    if (!stream_) return false;
    channels_ = channels;
    rate_ = rate;
    frames_per_buffer_ = rate / 20;
    for (auto& buffer : buffers_) {
        buffer.samples.assign(frames_per_buffer_ * channels_, 0);
        buffer.queued = false;
    }
    converted_.reserve(frames_per_buffer_ * channels_);
    dsp_.prepare(rate_);
    apply_volume();
    return true;
}

void Output::close()
{
    if (stream_) {
        ops_->flush(ops_->context, stream_);
        ops_->close(ops_->context, stream_);
    }
    stream_ = 0;
    queued_.clear();
    pending_samples_ = 0;
    current_ = nullptr;
    channels_ = rate_ = frames_per_buffer_ = 0;
    paused_ = false;
}

void Output::apply_volume()
{
    if (stream_ && !paused_) ops_->volume(ops_->context, stream_, volume_);
}
void Output::pause()
{
    if (stream_ && !paused_) {
        paused_ = true;
        ops_->volume(ops_->context, stream_, 0.0f);
    }
}
void Output::resume()
{
    if (stream_ && paused_) {
        paused_ = false;
        apply_volume();
    }
}

void Output::flush()
{
    if (stream_) ops_->flush(ops_->context, stream_);
    for (auto& buffer : buffers_) buffer.queued = false;
    queued_.clear();
    pending_samples_ = 0;
    current_ = nullptr;
}

bool Output::refresh_buffers()
{
    if (!stream_) return false;
    // A flush may have removed every outstanding buffer at once.
    if (!pending_samples_) {
        queued_.clear();
        for (auto& buffer : buffers_) buffer.queued = false;
    }
    const size_t stillQueued = std::min(pending_samples_, ops_->queued(ops_->context, stream_));
    size_t consumed = pending_samples_ - stillQueued;
    while (consumed && !queued_.empty()) {
        auto take = std::min(consumed, queued_.front()->samples.size());
        queued_.front()->samples.resize(queued_.front()->samples.size() - take);
        consumed -= take;
        pending_samples_ -= take;
        if (queued_.front()->samples.empty()) {
            queued_.front()->queued = false;
            queued_.pop_front();
        }
    }
    // Keep the original six-buffer memory and frame counts. Resizing during
    // accounting is only a bookkeeping length, not the playback buffer length.
    return true;
}

int16_t* Output::acquire(int waitMs, size_t* frames)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (stream_) refresh_buffers();
        for (auto& buffer : buffers_) {
            if (!buffer.queued) {
                current_ = &buffer;
                buffer.samples.resize(frames_per_buffer_ * channels_);
                *frames = frames_per_buffer_;
                return buffer.samples.data();
            }
        }
        if (attempt == 0) sleep_ms(waitMs);
    }
    return nullptr;
}

bool Output::submit_pcm(const Buffer& buffer, size_t frames)
{
    const size_t samples = frames * channels_;
    converted_.resize(samples);
    for (size_t i = 0; i < samples; ++i)
        converted_[i] = static_cast<float>(buffer.samples[i]) / 32768.0f;
    const size_t result = ops_->write(ops_->context, stream_, converted_.data(), samples);
    return result == samples;
}

void Output::submit(size_t frames, int volume, float extra, const SpatialParams& spatial)
{
    if (!current_ || !stream_) return;
    const float v = std::clamp(volume, 0, 100) / 100.0f;
    const float gain = 0.79f * std::pow(v, 1.66f);
    const size_t n = frames * channels_;
    const float from = last_extra_, step = frames ? (extra - from) / static_cast<float>(frames) : 0.0f;
    auto gain_at = [&](size_t frame) { return gain * (from + step * static_cast<float>(frame)); };
    if (channels_ == 2) dsp_.process(current_->samples.data(), frames, spatial, gain_at);
    else {
        for (size_t frame = 0; frame < frames; ++frame)
            current_->samples[frame] = static_cast<int16_t>(current_->samples[frame] * gain_at(frame));
    }
    last_extra_ = extra;
    // Keep the buffer size stable so queue accounting uses this submission,
    // rather than the next acquire replacing its contents.
    const size_t actuallyWrite = std::min(frames, current_->samples.size() / channels_);
    if (actuallyWrite == frames && !paused_ && submit_pcm(*current_, frames)) {
        if (pending_samples_ + n > rate_ * channels_) {
            ops_->flush(ops_->context, stream_);
            for (auto& buffer : buffers_) buffer.queued = false;
            queued_.clear();
            pending_samples_ = 0;
        }
        current_->queued = true;
        current_->samples.resize(n);
        queued_.push_back(current_);
        pending_samples_ += n;
    }
    current_ = nullptr;
}

} // namespace fm::platform
