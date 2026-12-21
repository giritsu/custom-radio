// shell_tags.cpp  --  see shell_tags.hpp.
#include "shell_tags.hpp"
#include "platform/base.hpp"

#if !defined(CUSTOM_RADIO_HAVE_FFMPEG)
#define CUSTOM_RADIO_HAVE_FFMPEG 1
#endif

#if CUSTOM_RADIO_HAVE_FFMPEG

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

namespace fm {
namespace {

void copy_tag(AVFormatContext* format, const char* key, std::string& out)
{
    if (const AVDictionaryEntry* tag = av_dict_get(format->metadata, key, nullptr, 0); tag && tag->value)
        out = tag->value;
}

} // namespace

bool shell_tags(const std::wstring& path, std::string& title, std::string& artist, double& seconds)
{
    AVFormatContext* format = nullptr;
    const std::string native_path = platform::path(path).string();
    if (avformat_open_input(&format, native_path.c_str(), nullptr, nullptr) < 0) return false;
    const int info = avformat_find_stream_info(format, nullptr);
    if (info >= 0) {
        copy_tag(format, "title", title);
        copy_tag(format, "artist", artist);
        if (artist.empty()) copy_tag(format, "author", artist);
        if (format->duration != AV_NOPTS_VALUE && format->duration > 0)
            seconds = static_cast<double>(format->duration) / AV_TIME_BASE;
    }
    avformat_close_input(&format);
    return info >= 0;
}

} // namespace fm

#else // !CUSTOM_RADIO_HAVE_FFMPEG

namespace fm {

bool shell_tags(const std::wstring&, std::string&, std::string&, double&)
{
    return false;
}

} // namespace fm

#endif // CUSTOM_RADIO_HAVE_FFMPEG
