// Native artwork loading: encoded MPRIS images, sidecar files and embedded audio-tag pictures.
#include "cover_art.hpp"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <taglib/attachedpictureframe.h>
#include <taglib/flacfile.h>
#include <taglib/flacpicture.h>
#include <taglib/id3v2tag.h>
#include <taglib/mp4coverart.h>
#include <taglib/mp4file.h>
#include <taglib/mp4tag.h>
#include <taglib/mpegfile.h>
#include <taglib/oggflacfile.h>
#include <taglib/opusfile.h>
#include <taglib/vorbisfile.h>
#include <taglib/xiphcomment.h>

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "platform/base.hpp"

namespace fm {
namespace {

constexpr int kMaxSide = 192;
constexpr size_t kMaxArt = 16u << 20;

uint64_t hash_bytes(const uint8_t* data, size_t size)
{
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 1099511628211ull;
    }
    return h == 0 ? 1ull : h;
}

std::vector<uint8_t> encode_pixbuf(GdkPixbuf* pixbuf, bool has_alpha)
{
    std::vector<uint8_t> out;
    if (!pixbuf) return out;
    gchar* buf = nullptr;
    gsize len = 0;
    GError* err = nullptr;
    gboolean ok = FALSE;
    if (!has_alpha) {
        ok = gdk_pixbuf_save_to_buffer(pixbuf, &buf, &len, "jpeg", &err, "quality", "88", nullptr);
        if (!ok && err) { g_error_free(err); err = nullptr; }
    }
    if (!ok) {
        ok = gdk_pixbuf_save_to_buffer(pixbuf, &buf, &len, "png", &err, "compression", "1", nullptr);
        if (err) { g_error_free(err); err = nullptr; }
    }
    if (ok && buf && len > 0 && len <= 4 * 1024 * 1024) {
        out.assign(reinterpret_cast<const uint8_t*>(buf), reinterpret_cast<const uint8_t*>(buf) + len);
    }
    if (buf) g_free(buf);
    return out;
}

bool decode_memory(const uint8_t* data, size_t size, std::shared_ptr<const CoverImage>& out)
{
    out.reset();
    if (!data || !size || size > kMaxArt) return false;
    GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
    if (!loader) return false;
    GError* error = nullptr;
    const bool written = gdk_pixbuf_loader_write(loader, data, static_cast<gsize>(size), &error);
    if (error) { g_error_free(error); error = nullptr; }
    const bool closed = written && gdk_pixbuf_loader_close(loader, &error);
    if (error) g_error_free(error);
    GdkPixbuf* source = closed ? gdk_pixbuf_loader_get_pixbuf(loader) : nullptr;
    if (source) g_object_ref(source);
    g_object_unref(loader);
    if (!source) return false;

    const int width = gdk_pixbuf_get_width(source), height = gdk_pixbuf_get_height(source);
    double scale = 1.0;
    if (std::max(width, height) > kMaxSide) scale = static_cast<double>(kMaxSide) / std::max(width, height);
    const int out_width = std::max(1, static_cast<int>(width * scale + 0.5));
    const int out_height = std::max(1, static_cast<int>(height * scale + 0.5));
    GdkPixbuf* scaled = (out_width == width && out_height == height) ? gdk_pixbuf_copy(source)
        : gdk_pixbuf_scale_simple(source, out_width, out_height, GDK_INTERP_BILINEAR);
    g_object_unref(source);
    if (!scaled) return false;
    const bool had_alpha = gdk_pixbuf_get_has_alpha(scaled) != FALSE;
    std::vector<uint8_t> encoded = encode_pixbuf(scaled, had_alpha);
    if (!had_alpha) {
        GdkPixbuf* rgba = gdk_pixbuf_add_alpha(scaled, false, 0, 0, 0);
        g_object_unref(scaled);
        scaled = rgba;
    }
    if (!scaled || gdk_pixbuf_get_n_channels(scaled) != 4) {
        if (scaled) g_object_unref(scaled);
        return false;
    }
    auto image = std::make_shared<CoverImage>();
    image->w = out_width;
    image->h = out_height;
    image->rgba.resize(static_cast<size_t>(out_width) * out_height * 4);
    const uint8_t* pixels = gdk_pixbuf_read_pixels(scaled);
    const int stride = gdk_pixbuf_get_rowstride(scaled);
    for (int y = 0; y < out_height; ++y)
        std::copy_n(pixels + static_cast<size_t>(y) * stride, static_cast<size_t>(out_width) * 4,
                    image->rgba.data() + static_cast<size_t>(y) * out_width * 4);
    g_object_unref(scaled);
    if (!encoded.empty()) {
        image->content_hash = hash_bytes(encoded.data(), encoded.size());
        image->encoded = std::move(encoded);
    } else {
        image->content_hash = hash_bytes(image->rgba.data(), image->rgba.size());
    }
    out = std::move(image);
    return true;
}

bool read_file(const std::filesystem::path& file, std::vector<uint8_t>& bytes)
{
    bytes.clear();
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamoff size = in.tellg();
    if (size <= 0 || static_cast<uint64_t>(size) > kMaxArt) return false;
    bytes.resize(static_cast<size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!in) bytes.clear();
    return !bytes.empty();
}

bool embedded_picture(const std::filesystem::path& file, std::vector<uint8_t>& bytes)
{
    bytes.clear();
    std::string extension = platform::narrow(platform::path_text(file.extension()));
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    TagLib::ByteVector picture;
    if (extension == ".mp3" || extension == ".mp2" || extension == ".aac") {
        TagLib::MPEG::File audio(file.c_str());
        if (audio.isValid() && audio.ID3v2Tag()) {
            const auto& frames = audio.ID3v2Tag()->frameListMap()["APIC"];
            if (!frames.isEmpty()) {
                if (auto* frame = dynamic_cast<TagLib::ID3v2::AttachedPictureFrame*>(frames.front()))
                    picture = frame->picture();
            }
        }
    } else if (extension == ".flac") {
        TagLib::FLAC::File audio(file.c_str());
        if (audio.isValid() && !audio.pictureList().isEmpty()) picture = audio.pictureList().front()->render();
    } else if (extension == ".m4a" || extension == ".mp4" || extension == ".m4b") {
        TagLib::MP4::File audio(file.c_str());
        if (audio.isValid() && audio.tag() && audio.tag()->contains("covr")) {
            const auto covers = audio.tag()->item("covr").toCoverArtList();
            if (!covers.isEmpty()) picture = covers.front().data();
        }
    } else if (extension == ".ogg" || extension == ".oga" || extension == ".ogaflac") {
        TagLib::Ogg::Vorbis::File audio(file.c_str());
        if (audio.isValid() && audio.tag() && !audio.tag()->pictureList().isEmpty())
            picture = audio.tag()->pictureList().front()->render();
        if (picture.isEmpty()) {
            TagLib::Ogg::FLAC::File flac(file.c_str());
            if (flac.isValid() && flac.tag() && !flac.tag()->pictureList().isEmpty())
                picture = flac.tag()->pictureList().front()->render();
        }
    } else if (extension == ".opus") {
        TagLib::Ogg::Opus::File audio(file.c_str());
        if (audio.isValid() && audio.tag() && !audio.tag()->pictureList().isEmpty())
            picture = audio.tag()->pictureList().front()->render();
    }
    if (picture.isEmpty() || picture.size() > kMaxArt) return false;
    bytes.assign(picture.begin(), picture.end());
    return true;
}

bool folder_picture(const std::filesystem::path& file, std::filesystem::path& picture)
{
    static const char* const names[] = {"cover.jpg", "cover.jpeg", "cover.png", "folder.jpg", "folder.jpeg",
                                       "folder.png", "front.jpg", "front.png", "albumart.jpg", "albumartsmall.jpg"};
    std::error_code ec;
    for (const char* name : names) {
        const std::filesystem::path candidate = file.parent_path() / name;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            picture = candidate;
            return true;
        }
    }
    return false;
}

} // namespace

void CoverArt::start(LogFn log)
{
    stop();
    log_ = log;
    quit_ = false;
    thread_ = std::thread([this] { worker(); });
}

void CoverArt::stop()
{
    if (!thread_.joinable()) return;
    {
        std::lock_guard lock(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    thread_.join();
    std::lock_guard lock(mu_);
    quit_ = false;
    pending_ = in_flight_ = false;
    want_key_.clear();
    image_.reset();
    done_key_.clear();
    mem_.clear();
}

bool CoverArt::load(const Request& request, std::shared_ptr<const CoverImage>& out)
{
    out.reset();
    if (request.art && !request.art->empty() && decode_memory(request.art->data(), request.art->size(), out)) return true;
    if (request.file.empty()) return false;
    const std::filesystem::path file = platform::path(request.file);
    std::filesystem::path picture;
    std::vector<uint8_t> bytes;
    if (folder_picture(file, picture) && read_file(picture, bytes) && decode_memory(bytes.data(), bytes.size(), out)) return true;
    if (embedded_picture(file, bytes) && decode_memory(bytes.data(), bytes.size(), out)) return true;
    return false;
}

void CoverArt::worker()
{
    for (;;) {
        Request request;
        {
            std::unique_lock lock(mu_);
            cv_.wait(lock, [&] { return quit_ || pending_; });
            if (quit_) break;
            request = want_;
            pending_ = false;
            in_flight_ = true;
        }
        std::shared_ptr<const CoverImage> image;
        bool ok = false;
        const std::string cache_key = (!request.art && !request.file.empty())
            ? platform::narrow(request.file) : request.key;
        if (auto it = mem_.find(cache_key); it != mem_.end()) {
            image = it->second;
            ok = image != nullptr;
        } else {
            ok = load(request, image);
            if (log_) {
                if (ok && image) log_("cover: %dx%d (%zu bytes) for %s", image->w, image->h, image->encoded.size(),
                                      request.what.empty() ? request.key.c_str() : request.what.c_str());
                else log_("cover: no picture for %s", request.what.empty() ? request.key.c_str() : request.what.c_str());
            }
        }
        {
            std::lock_guard lock(mu_);
            in_flight_ = false;
            if (want_key_ == request.key) {
                image_ = image;
                done_key_ = request.key;
            }
            if (ok && image) {
                if (mem_.size() >= 16) mem_.clear();
                mem_[cache_key] = image;
            }
        }
    }
}

std::shared_ptr<const CoverImage> CoverArt::tick(const std::string& key, const std::wstring& file,
                                                 const std::shared_ptr<const std::vector<uint8_t>>& art,
                                                 const std::string& what, bool* ready)
{
    if (key.empty()) {
        if (ready) *ready = true;
        return {};
    }
    std::shared_ptr<const CoverImage> image;
    bool is_ready = false;
    {
        std::lock_guard lock(mu_);
        if (key != want_key_) {
            want_key_ = key;
            want_ = Request{key, file, art, what};
            image_.reset();
            done_key_.clear();
            pending_ = true;
            cv_.notify_one();
        }
        if (done_key_ == key) {
            image = image_;
            is_ready = true;
        }
    }
    if (ready) *ready = is_ready;
    return image;
}

} // namespace fm
