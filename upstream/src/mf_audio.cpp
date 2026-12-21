// mf_audio.cpp  --  see mf_audio.hpp.
#include "mf_audio.hpp"

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propidl.h>

#include <algorithm>
#include <cstring>

namespace fm {
namespace {
template <class T> void release(T*& p)
{
    if (p) { p->Release(); p = nullptr; }
}
}

MfAudioFile::~MfAudioFile()
{
    release(reader_);
    if (started_) MFShutdown();
}

bool MfAudioFile::open(const std::wstring& path)
{
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return false;
    started_ = true;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader_))) return false;
    // Only the first audio track (an .mp4 video's picture is never decoded).
    reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE))) return false;

    UINT32 native_ch = 2;
    IMFMediaType* native = nullptr;
    if (SUCCEEDED(reader_->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &native))) {
        native->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &native_ch);
        release(native);
    }
    // Ask the decoder for 16-bit PCM at the song's own rate; stereo when the song has more channels.
    IMFMediaType* want = nullptr;
    if (FAILED(MFCreateMediaType(&want))) return false;
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (native_ch > 2) want->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    const HRESULT hr = reader_->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, want);
    release(want);
    if (FAILED(hr)) return false;

    IMFMediaType* got = nullptr;
    if (FAILED(reader_->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &got))) return false;
    UINT32 ch = 0, rate = 0, bits = 0;
    got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
    got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    got->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
    release(got);
    if (ch == 0 || rate == 0 || bits != 16) return false;
    src_ch_ = ch;
    channels_ = ch > 2 ? 2 : ch;   // a decoder that won't mix down: the first two channels
    rate_ = rate;

    PROPVARIANT dur;
    PropVariantInit(&dur);
    if (SUCCEEDED(reader_->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &dur)) &&
        dur.vt == VT_UI8)
        length_ = dur.uhVal.QuadPart * rate_ / 10000000ull;   // 100 ns units
    PropVariantClear(&dur);
    return true;
}

bool MfAudioFile::fill()
{
    buf_.clear();
    buf_pos_ = 0;
    while (!ended_) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample* sample = nullptr;
        const HRESULT hr = reader_->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, &ts, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            release(sample);
            ended_ = true;
            return false;
        }
        if (!sample) continue;
        IMFMediaBuffer* mb = nullptr;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&mb))) {
            BYTE* data = nullptr;
            DWORD len = 0;
            if (SUCCEEDED(mb->Lock(&data, nullptr, &len))) {
                const size_t frames = len / (2 * src_ch_);
                const int16_t* in = reinterpret_cast<const int16_t*>(data);
                // After a seek: start exactly at the asked frame (the decoder starts at the piece holding it).
                size_t first = 0;
                if (skip_to_) {
                    const uint64_t at = ts > 0 ? (uint64_t)ts * rate_ / 10000000ull : 0;
                    if (skip_to_ > at) first = (size_t)std::min<uint64_t>(skip_to_ - at, frames);
                    if (first < frames) skip_to_ = 0;
                }
                buf_.resize((frames - first) * channels_);
                for (size_t f = first; f < frames; ++f)
                    for (unsigned c = 0; c < channels_; ++c) buf_[(f - first) * channels_ + c] = in[f * src_ch_ + c];
                mb->Unlock();
            }
            release(mb);
        }
        release(sample);
        if (!buf_.empty()) return true;
    }
    return false;
}

size_t MfAudioFile::read(int16_t* out, size_t frames)
{
    if (!reader_) return 0;
    size_t done = 0;
    while (done < frames) {
        const size_t have = buf_.size() / channels_ - buf_pos_;
        if (have == 0) {
            if (!fill()) break;
            continue;
        }
        const size_t n = std::min(have, frames - done);
        memcpy(out + done * channels_, buf_.data() + buf_pos_ * channels_, n * channels_ * sizeof(int16_t));
        buf_pos_ += n;
        done += n;
    }
    return done;
}

bool MfAudioFile::seek(uint64_t frame)
{
    if (!reader_ || !rate_) return false;
    PROPVARIANT pos;
    PropVariantInit(&pos);
    pos.vt = VT_I8;
    pos.hVal.QuadPart = (LONGLONG)(frame * 10000000ull / rate_);
    const HRESULT hr = reader_->SetCurrentPosition(GUID_NULL, pos);
    PropVariantClear(&pos);
    if (FAILED(hr)) return false;
    buf_.clear();
    buf_pos_ = 0;
    ended_ = false;
    skip_to_ = frame;
    return true;
}

} // namespace fm
