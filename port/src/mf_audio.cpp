// mf_audio.cpp  --  see mf_audio.hpp.
#include "mf_audio.hpp"
#include "platform/base.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

#if !defined(CUSTOM_RADIO_HAVE_FFMPEG)
#define CUSTOM_RADIO_HAVE_FFMPEG 1
#endif

#if CUSTOM_RADIO_HAVE_FFMPEG

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mathematics.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

namespace fm {

struct MfAudioFile::Impl {
    AVFormatContext* format = nullptr;
    AVCodecContext* codec = nullptr;
    SwrContext* swr = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    AVRational time_base{};
    int stream = -1;
    int64_t origin = 0;
    unsigned channels = 0, rate = 0;
    uint64_t length = 0, decoded_frames = 0, pass_start = 0;
    bool length_exact = false;
    int64_t timeline_next = 0;
    int64_t skip_to = -1;
    std::vector<int16_t> buf, converted;
    size_t buf_pos = 0;
    bool draining = false, ended = false, first_seek_frame = false;

    int64_t frame_position() const
    {
        if (frame->best_effort_timestamp == AV_NOPTS_VALUE) return timeline_next;
        return av_rescale_q_rnd(frame->best_effort_timestamp - origin, time_base,
                                AVRational{1, static_cast<int>(rate)}, AV_ROUND_NEAR_INF);
    }

    void finish_clean()
    {
        ended = true;
        if (!length_exact) {
            length = pass_start + decoded_frames;
            length_exact = true;
        }
    }

    ~Impl()
    {
        if (swr) swr_free(&swr);
        if (frame) av_frame_free(&frame);
        if (packet) av_packet_free(&packet);
        if (codec) avcodec_free_context(&codec);
        if (format) avformat_close_input(&format);
    }

    bool configure_converter()
    {
        if (swr) swr_free(&swr);
        AVChannelLayout in{}, out{};
        if (codec->ch_layout.nb_channels > 0)
            av_channel_layout_copy(&in, &codec->ch_layout);
        else
            av_channel_layout_default(&in, static_cast<int>(channels));
        av_channel_layout_default(&out, static_cast<int>(channels));
        const int ret = swr_alloc_set_opts2(&swr, &out, AV_SAMPLE_FMT_S16, static_cast<int>(rate),
                                            &in, codec->sample_fmt, static_cast<int>(rate), 0, nullptr);
        av_channel_layout_uninit(&in);
        av_channel_layout_uninit(&out);
        return ret >= 0 && swr && swr_init(swr) >= 0;
    }

    bool receive_frame()
    {
        for (;;) {
            int ret = avcodec_receive_frame(codec, frame);
            if (ret >= 0) return true;
            if (ret == AVERROR_EOF) { finish_clean(); return false; }
            if (ret != AVERROR(EAGAIN)) { ended = true; return false; }
            if (draining) { finish_clean(); return false; }
            for (;;) {
                ret = av_read_frame(format, packet);
                if (ret < 0) {
                    draining = true;
                    avcodec_send_packet(codec, nullptr);
                    break;
                }
                if (packet->stream_index != stream) { av_packet_unref(packet); continue; }
                ret = avcodec_send_packet(codec, packet);
                av_packet_unref(packet);
                if (ret < 0 && ret != AVERROR(EAGAIN)) { ended = true; return false; }
                break;
            }
        }
    }

    bool convert_frame()
    {
        const int64_t at = frame_position();
        int64_t first = 0;
        if (at < 0) first = -at;
        if (skip_to >= 0 && skip_to > at) first = std::max(first, skip_to - at);
        timeline_next = at + frame->nb_samples;
        if (first >= frame->nb_samples) { av_frame_unref(frame); return true; }

        // Input and output deliberately use the native sample rate, so no resampling delay accumulates.
        const int capacity = frame->nb_samples;
        converted.resize(static_cast<size_t>(capacity) * channels);
        uint8_t* out[] = {reinterpret_cast<uint8_t*>(converted.data())};
        const int got = swr_convert(swr, out, capacity,
                                    const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
        if (got < 0) { av_frame_unref(frame); ended = true; return false; }
        if (first < got) {
            uint64_t count = static_cast<uint64_t>(got - first);
            if (length_exact) {
                const uint64_t at_end = pass_start + decoded_frames;
                count = at_end < length ? std::min(count, length - at_end) : 0;
            }
            if (count) {
                const size_t begin = static_cast<size_t>(first) * channels;
                const size_t end = begin + static_cast<size_t>(count) * channels;
                buf.insert(buf.end(), converted.begin() + begin, converted.begin() + end);
                decoded_frames += count;
                if (skip_to >= 0) skip_to = -1;
            } else if (length_exact) {
                ended = true;   // seeking must not expose extra codec priming beyond the known EOF
            }
        }
        av_frame_unref(frame);
        return true;
    }

    bool reset_at(int64_t timestamp, uint64_t target)
    {
        if (av_seek_frame(format, stream, timestamp, AVSEEK_FLAG_BACKWARD) < 0) return false;
        avcodec_flush_buffers(codec);
        av_packet_unref(packet);
        av_frame_unref(frame);
        buf.clear();
        converted.clear();
        buf_pos = 0;
        draining = ended = first_seek_frame = false;
        decoded_frames = 0;
        pass_start = target;
        timeline_next = 0;
        skip_to = static_cast<int64_t>(std::min<uint64_t>(target, static_cast<uint64_t>(INT64_MAX)));
        return configure_converter();
    }
};

MfAudioFile::MfAudioFile() = default;
MfAudioFile::~MfAudioFile() = default;

unsigned MfAudioFile::channels() const { return impl_ ? impl_->channels : 0; }
unsigned MfAudioFile::rate() const { return impl_ ? impl_->rate : 0; }
uint64_t MfAudioFile::length() const { return impl_ ? impl_->length : 0; }

bool MfAudioFile::open(const std::wstring& path)
{
    impl_.reset();
    path_ = path;
    auto p = std::make_unique<Impl>();
    const std::string native_path = platform::path(path).string();
    if (avformat_open_input(&p->format, native_path.c_str(), nullptr, nullptr) < 0) return false;
    if (avformat_find_stream_info(p->format, nullptr) < 0) return false;

    for (unsigned i = 0; i < p->format->nb_streams; ++i) {
        AVStream* s = p->format->streams[i];
        if (s->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        const AVCodec* decoder = avcodec_find_decoder(s->codecpar->codec_id);
        if (!decoder) return false;
        p->stream = static_cast<int>(i);
        p->codec = avcodec_alloc_context3(decoder);
        if (!p->codec || avcodec_parameters_to_context(p->codec, s->codecpar) < 0) return false;
        p->codec->pkt_timebase = s->time_base;
        if (avcodec_open2(p->codec, decoder, nullptr) < 0) return false;
        p->time_base = s->time_base;
        p->rate = static_cast<unsigned>(p->codec->sample_rate);
        const int source_channels = p->codec->ch_layout.nb_channels;
        p->channels = static_cast<unsigned>(std::min(source_channels, 2));
        if (!p->rate || !p->channels || p->codec->sample_fmt == AV_SAMPLE_FMT_NONE) return false;
        p->origin = s->start_time == AV_NOPTS_VALUE ? 0 : s->start_time;
        if (s->duration != AV_NOPTS_VALUE && s->duration > 0)
            p->length = static_cast<uint64_t>(av_rescale_q(s->duration, s->time_base,
                                                          AVRational{1, static_cast<int>(p->rate)}));
        else if (p->format->duration != AV_NOPTS_VALUE && p->format->duration > 0)
            p->length = static_cast<uint64_t>(av_rescale_q(p->format->duration, AV_TIME_BASE_Q,
                                                          AVRational{1, static_cast<int>(p->rate)}));
        break;
    }
    if (p->stream < 0) return false;
    p->packet = av_packet_alloc();
    p->frame = av_frame_alloc();
    if (!p->packet || !p->frame || !p->configure_converter()) return false;
    impl_ = std::move(p);
    return true;
}

bool MfAudioFile::restart(uint64_t frame)
{
    const bool had_length = impl_ && impl_->length_exact;
    const uint64_t known_length = had_length ? impl_->length : 0;
    if (path_.empty() || !open(path_)) return false;
    if (had_length) { impl_->length = known_length; impl_->length_exact = true; }
    impl_->pass_start = impl_->skip_to = static_cast<int64_t>(std::min<uint64_t>(frame, static_cast<uint64_t>(INT64_MAX)));
    return true;
}

bool MfAudioFile::fill()
{
    Impl& p = *impl_;
    p.buf.clear();
    p.buf_pos = 0;
    while (!p.ended && p.buf.empty()) {
        if (!p.receive_frame()) break;
        if (p.first_seek_frame) {
            p.first_seek_frame = false;
            if (p.frame->best_effort_timestamp != AV_NOPTS_VALUE && p.skip_to >= 0 && p.frame_position() > p.skip_to) {
                // A demuxer may seek past a non-keyframe target. Restart at the first audio timestamp and
                // discard forward so this still lands exactly on the requested PCM frame.
                const uint64_t target = static_cast<uint64_t>(p.skip_to);
                if (!restart(target)) return false;
                return fill();
            }
        }
        if (!p.convert_frame()) break;
    }
    return !p.buf.empty();
}

size_t MfAudioFile::read(int16_t* out, size_t frames)
{
    if (!impl_) return 0;
    size_t done = 0;
    while (done < frames) {
        // fill() can reopen a demuxer after a failed seek; never retain its state across that call.
        Impl& p = *impl_;
        const size_t have = p.buf.size() / p.channels - p.buf_pos;
        if (!have) {
            if (!fill()) break;
            continue;
        }
        const size_t n = std::min(have, frames - done);
        std::memcpy(out + done * p.channels, p.buf.data() + p.buf_pos * p.channels,
                    n * p.channels * sizeof(int16_t));
        p.buf_pos += n;
        done += n;
    }
    return done;
}

bool MfAudioFile::seek(uint64_t frame)
{
    if (!impl_ || !impl_->rate || frame > static_cast<uint64_t>(INT64_MAX)) return false;
    Impl& p = *impl_;
    if (p.length_exact && frame >= p.length) {
        if (frame != p.length) return false;
        p.buf.clear();
        p.buf_pos = 0;
        p.ended = true;
        return true;
    }
    const int64_t timestamp = p.origin + av_rescale_q(frame, AVRational{1, static_cast<int>(p.rate)}, p.time_base);
    if (!p.reset_at(timestamp, frame)) return restart(frame);
    p.first_seek_frame = true;
    return true;
}

} // namespace fm

#else // !CUSTOM_RADIO_HAVE_FFMPEG

#include "youtube.hpp"
#include <filesystem>

namespace fm {

struct MfAudioFile::Impl {
    PcmProcess proc;
    std::string native_path;
    unsigned channels = 2;
    unsigned rate = 48000;
    std::vector<int16_t> preload;
    size_t preload_pos = 0;
};

MfAudioFile::MfAudioFile() = default;
MfAudioFile::~MfAudioFile() = default;

unsigned MfAudioFile::channels() const { return impl_ ? impl_->channels : 0; }
unsigned MfAudioFile::rate() const { return impl_ ? impl_->rate : 0; }
uint64_t MfAudioFile::length() const { return 0; }

bool MfAudioFile::open(const std::wstring& path)
{
    impl_.reset();
    path_ = path;
    const std::filesystem::path fs_path = platform::path(path);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(fs_path, ec)) return false;

    auto p = std::make_unique<Impl>();
    p->native_path = fs_path.string();
    if (!p->proc.start(p->native_path, 0.0, false)) return false;

    // Verify ffmpeg actually decodes PCM from this file before accepting it.
    std::vector<int16_t> probe(2048 * 2);
    const size_t got = p->proc.read(probe.data(), 2048);
    if (got == 0) return false;
    probe.resize(got * 2);
    p->preload = std::move(probe);
    impl_ = std::move(p);
    return true;
}

bool MfAudioFile::restart(uint64_t frame)
{
    if (!impl_) return false;
    impl_->preload.clear();
    impl_->preload_pos = 0;
    const double seconds = static_cast<double>(frame) / static_cast<double>(impl_->rate);
    return impl_->proc.start(impl_->native_path, seconds, false);
}

bool MfAudioFile::fill() { return false; }

size_t MfAudioFile::read(int16_t* out, size_t frames)
{
    if (!impl_ || !out || frames == 0) return 0;
    size_t done = 0;
    if (impl_->preload_pos < impl_->preload.size() / 2) {
        const size_t avail = impl_->preload.size() / 2 - impl_->preload_pos;
        const size_t take = std::min(avail, frames);
        std::memcpy(out, impl_->preload.data() + impl_->preload_pos * 2, take * 2 * sizeof(int16_t));
        impl_->preload_pos += take;
        done += take;
        if (impl_->preload_pos >= impl_->preload.size() / 2) {
            impl_->preload.clear();
            impl_->preload_pos = 0;
        }
    }
    if (done < frames) {
        done += impl_->proc.read(out + done * 2, frames - done);
    }
    return done;
}

bool MfAudioFile::seek(uint64_t frame)
{
    return restart(frame);
}

} // namespace fm

#endif // CUSTOM_RADIO_HAVE_FFMPEG
