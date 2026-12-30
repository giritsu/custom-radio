// Native artwork loading: encoded MPRIS images, sidecar files and embedded audio-tag pictures.
#include "cover_art.hpp"

#if !defined(CUSTOM_RADIO_HAVE_GDK_PIXBUF)
#define CUSTOM_RADIO_HAVE_GDK_PIXBUF 1
#endif
#if !defined(CUSTOM_RADIO_HAVE_TAGLIB)
#define CUSTOM_RADIO_HAVE_TAGLIB 1
#endif

#if CUSTOM_RADIO_HAVE_GDK_PIXBUF
#include <gdk-pixbuf/gdk-pixbuf.h>
#endif
#if CUSTOM_RADIO_HAVE_TAGLIB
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
#endif

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sys/resource.h>

#include "platform/base.hpp"
#include "server_music.hpp"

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

#if CUSTOM_RADIO_HAVE_GDK_PIXBUF
bool decode_square_rgba(const uint8_t* data, size_t size, int target, float tall, std::vector<uint8_t>& rgba)
{
    rgba.clear();
    if (!data || !size || size > kMaxArt || target <= 0) return false;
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
    if (width <= 0 || height <= 0) {
        g_object_unref(source);
        return false;
    }
    // Center-crop to a square (tall = the share of the height holding the picture, dropping the
    // bars above and below a YouTube thumbnail) and scale to target x target so PengVIn's
    // streaming RGBA8 canvas is allocated once and updated in-place without texture churn.
    const float share = std::clamp(tall, 0.05f, 1.0f);
    const int side = std::max(1, std::min(width, static_cast<int>(height * share)));
    const int crop_x = (width - side) / 2;
    const int crop_y = (height - side) / 2;
    GdkPixbuf* cropped = (side == width && side == height)
        ? source
        : gdk_pixbuf_new_subpixbuf(source, crop_x, crop_y, side, side);
    if (!cropped) {
        g_object_unref(source);
        return false;
    }
    GdkPixbuf* scaled = (side == target)
        ? gdk_pixbuf_copy(cropped)
        : gdk_pixbuf_scale_simple(cropped, target, target, GDK_INTERP_BILINEAR);
    if (cropped != source) g_object_unref(cropped);
    g_object_unref(source);
    if (!scaled) return false;
    if (gdk_pixbuf_get_has_alpha(scaled) == FALSE) {
        GdkPixbuf* with_alpha = gdk_pixbuf_add_alpha(scaled, false, 0, 0, 0);
        g_object_unref(scaled);
        scaled = with_alpha;
    }
    if (!scaled || gdk_pixbuf_get_n_channels(scaled) != 4) {
        if (scaled) g_object_unref(scaled);
        return false;
    }
    rgba.resize(static_cast<size_t>(target) * target * 4);
    const uint8_t* pixels = gdk_pixbuf_read_pixels(scaled);
    const int stride = gdk_pixbuf_get_rowstride(scaled);
    for (int y = 0; y < target; ++y)
        std::copy_n(pixels + static_cast<size_t>(y) * stride, static_cast<size_t>(target) * 4,
                    rgba.data() + static_cast<size_t>(y) * target * 4);
    g_object_unref(scaled);
    return true;
}

bool decode_memory(const uint8_t* data, size_t size, std::shared_ptr<const CoverImage>& out)
{
    out.reset();
    std::vector<uint8_t> rgba;
    if (!decode_square_rgba(data, size, kMaxSide, 1.0f, rgba)) return false;
    auto image = std::make_shared<CoverImage>();
    image->w = kMaxSide;
    image->h = kMaxSide;
    image->rgba = std::move(rgba);
    image->content_hash = hash_bytes(image->rgba.data(), image->rgba.size());
    out = std::move(image);
    return true;
}
#else
bool looks_like_image(const uint8_t* data, size_t size)
{
    if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return true; // JPEG
    if (size >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G' &&
        data[4] == 0x0D && data[5] == 0x0A && data[6] == 0x1A && data[7] == 0x0A) return true; // PNG
    if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) return true; // WebP
    return false;
}

bool decode_memory(const uint8_t* data, size_t size, std::shared_ptr<const CoverImage>& out)
{
    out.reset();
    if (!data || !size || size > 4 * 1024 * 1024 || !looks_like_image(data, size)) return false;
    auto image = std::make_shared<CoverImage>();
    image->w = kMaxSide;
    image->h = kMaxSide;
    image->encoded.assign(data, data + size);
    image->content_hash = hash_bytes(data, size);
    out = std::move(image);
    return true;
}
#endif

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

#if CUSTOM_RADIO_HAVE_TAGLIB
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
        if (audio.isValid() && !audio.pictureList().isEmpty()) picture = audio.pictureList().front()->data();
    } else if (extension == ".m4a" || extension == ".mp4" || extension == ".m4b") {
        TagLib::MP4::File audio(file.c_str());
        if (audio.isValid() && audio.tag() && audio.tag()->contains("covr")) {
            const auto covers = audio.tag()->item("covr").toCoverArtList();
            if (!covers.isEmpty()) picture = covers.front().data();
        }
    } else if (extension == ".ogg" || extension == ".oga" || extension == ".ogaflac") {
        TagLib::Ogg::Vorbis::File audio(file.c_str());
        if (audio.isValid() && audio.tag() && !audio.tag()->pictureList().isEmpty())
            picture = audio.tag()->pictureList().front()->data();
        if (picture.isEmpty()) {
            TagLib::Ogg::FLAC::File flac(file.c_str());
            if (flac.isValid() && flac.tag() && !flac.tag()->pictureList().isEmpty())
                picture = flac.tag()->pictureList().front()->data();
        }
    } else if (extension == ".opus") {
        TagLib::Ogg::Opus::File audio(file.c_str());
        if (audio.isValid() && audio.tag() && !audio.tag()->pictureList().isEmpty())
            picture = audio.tag()->pictureList().front()->data();
    }
    if (picture.isEmpty() || picture.size() > kMaxArt) return false;
    bytes.assign(picture.begin(), picture.end());
    return true;
}
#else
uint32_t read_be32(const uint8_t* p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
uint32_t read_syncsafe(const uint8_t* p)
{
    return (uint32_t(p[0] & 0x7F) << 21) | (uint32_t(p[1] & 0x7F) << 14) |
           (uint32_t(p[2] & 0x7F) << 7) | uint32_t(p[3] & 0x7F);
}

bool extract_id3v2_apic(std::ifstream& in, std::vector<uint8_t>& bytes)
{
    uint8_t hdr[10]{};
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(hdr), 10) || std::memcmp(hdr, "ID3", 3) != 0) return false;
    const uint8_t ver = hdr[3];
    if (ver != 3 && ver != 4) return false;
    const uint32_t tag_size = read_syncsafe(hdr + 6);
    if (tag_size < 10 || tag_size > kMaxArt) return false;
    size_t pos = 0;
    if (hdr[5] & 0x40) {
        uint8_t ext[4]{};
        if (!in.read(reinterpret_cast<char*>(ext), 4)) return false;
        const uint32_t ext_size = ver == 4 ? read_syncsafe(ext) : (read_be32(ext) + 4);
        if (ext_size < 4 || ext_size > tag_size) return false;
        in.seekg(static_cast<std::streamoff>(10 + ext_size));
        pos = ext_size;
    }
    while (pos + 10 <= tag_size) {
        uint8_t fhdr[10]{};
        if (!in.read(reinterpret_cast<char*>(fhdr), 10)) break;
        pos += 10;
        if (fhdr[0] == 0) break;
        const uint32_t fsize = ver == 4 ? read_syncsafe(fhdr + 4) : read_be32(fhdr + 4);
        if (fsize == 0 || fsize > tag_size - pos) break;
        if (std::memcmp(fhdr, "APIC", 4) == 0 && fsize <= kMaxArt) {
            std::vector<uint8_t> frame(fsize);
            if (!in.read(reinterpret_cast<char*>(frame.data()), fsize)) return false;
            size_t i = 0;
            if (ver == 4 && (fhdr[9] & 0x01)) {
                if (frame.size() <= 4) return false;
                i = 4; // skip ID3v2.4 Data Length Indicator
            }
            if (i >= frame.size()) return false;
            const uint8_t enc = frame[i++];
            while (i < frame.size() && frame[i] != 0) ++i; // MIME
            if (i + 2 >= frame.size()) return false;
            i += 2; // null + picture type
            if (enc == 1 || enc == 2) {
                while (i + 1 < frame.size() && !(frame[i] == 0 && frame[i + 1] == 0)) i += 2;
                i += 2;
            } else {
                while (i < frame.size() && frame[i] != 0) ++i;
                ++i;
            }
            if (i < frame.size() && frame.size() - i <= kMaxArt) {
                bytes.assign(frame.begin() + static_cast<std::ptrdiff_t>(i), frame.end());
                return !bytes.empty();
            }
            return false;
        }
        in.seekg(static_cast<std::streamoff>(fsize), std::ios::cur);
        pos += fsize;
    }
    return false;
}

bool extract_flac_picture(std::ifstream& in, std::vector<uint8_t>& bytes)
{
    char magic[4]{};
    in.seekg(0);
    if (!in.read(magic, 4) || std::memcmp(magic, "fLaC", 4) != 0) return false;
    bool last = false;
    while (!last) {
        uint8_t bhdr[4]{};
        if (!in.read(reinterpret_cast<char*>(bhdr), 4)) return false;
        last = (bhdr[0] & 0x80) != 0;
        const uint8_t type = bhdr[0] & 0x7F;
        const uint32_t blen = (uint32_t(bhdr[1]) << 16) | (uint32_t(bhdr[2]) << 8) | uint32_t(bhdr[3]);
        if (type == 6 && blen > 32 && blen <= kMaxArt) {
            std::vector<uint8_t> blk(blen);
            if (!in.read(reinterpret_cast<char*>(blk.data()), blen)) return false;
            size_t off = 4; // picture type
            if (off + 4 > blk.size()) return false;
            const uint32_t mime_len = read_be32(blk.data() + off); off += 4;
            if (mime_len > blk.size() - off) return false;
            off += mime_len;
            if (off + 4 > blk.size()) return false;
            const uint32_t desc_len = read_be32(blk.data() + off); off += 4;
            if (desc_len > blk.size() - off) return false;
            off += desc_len;
            if (off + 20 > blk.size()) return false;
            off += 16; // width, height, depth, colors
            const uint32_t data_len = read_be32(blk.data() + off); off += 4;
            if (data_len == 0 || data_len > blk.size() - off) return false;
            bytes.assign(blk.begin() + static_cast<std::ptrdiff_t>(off),
                         blk.begin() + static_cast<std::ptrdiff_t>(off + data_len));
            return true;
        }
        in.seekg(static_cast<std::streamoff>(blen), std::ios::cur);
    }
    return false;
}

bool embedded_picture(const std::filesystem::path& file, std::vector<uint8_t>& bytes)
{
    bytes.clear();
    std::string extension = platform::narrow(platform::path_text(file.extension()));
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".mp3" || extension == ".mp2" || extension == ".aac") {
        std::ifstream in(file, std::ios::binary);
        return in && extract_id3v2_apic(in, bytes);
    }
    if (extension == ".flac") {
        std::ifstream in(file, std::ios::binary);
        return in && extract_flac_picture(in, bytes);
    }
    return false;
}
#endif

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
    quitting_ = false;
    quit_ = false;
    thread_ = std::thread([this] { worker(); });
}

void CoverArt::stop()
{
    if (!thread_.joinable()) return;
    quitting_ = true;
    {
        std::lock_guard lock(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    thread_.join();
    std::lock_guard lock(mu_);
    quit_ = false;
    quitting_ = false;
    pending_ = in_flight_ = false;
    want_key_.clear();
    image_.reset();
    done_key_.clear();
    mem_.clear();
}

// A YouTube song's picture: its video's thumbnail (480 x 360, the picture between bars of 45),
// kept in cache/covers and cut to its middle square. Downloaded once (#171).
bool CoverArt::youtube_picture(const std::string& id, std::shared_ptr<const CoverImage>& out)
{
    out.reset();
    if (id.empty() || id.size() > 16 ||
        id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") != std::string::npos)
        return false;
    if (covers_dir_.empty()) return false;
    const std::filesystem::path dir = platform::path(covers_dir_);
    const std::filesystem::path file = dir / (id + ".jpg");
    std::error_code ec;
    std::vector<uint8_t> bytes;
    if (!read_file(file, bytes)) {
        static std::atomic<unsigned long long> offline_until{0};   // no answer: not asked again for a while
        if (platform::ticks() < offline_until.load()) return false;
        server::Get get;
        get.url = "https://i.ytimg.com/vi/" + id + "/hqdefault.jpg";
        get.agent = L"GTA6CustomRadio/2.1.1";
        get.receive_ms = 8000;
        get.follow_redirects = true;
        get.quit = &quitting_;
        std::string body;
        const unsigned long status = server::http_get(get, &body);
        if (!status) offline_until.store(platform::ticks() + 30000);
        if (status != 200 || body.empty()) return false;
        std::filesystem::create_directories(dir, ec);
        const std::filesystem::path part = platform::path(platform::path_text(file) + L".part");
        bool written = false;
        std::ofstream stream{part, std::ios::binary | std::ios::trunc};
        if (stream) {
            stream.write(body.data(), static_cast<std::streamsize>(body.size()));
            written = stream.good();
        }
        if (!written) {
            std::filesystem::remove(part, ec);
            return false;
        }
        std::filesystem::rename(part, file, ec);
        if (ec) {
            std::filesystem::remove(part, ec);
            return false;
        }
        bytes.assign(body.begin(), body.end());
    }
    auto image = std::make_shared<CoverImage>();
#if CUSTOM_RADIO_HAVE_GDK_PIXBUF
    if (!decode_square_rgba(bytes.data(), bytes.size(), kMaxSide, 0.75f, image->rgba)) return false;
    image->w = image->h = kMaxSide;
    image->content_hash = hash_bytes(image->rgba.data(), image->rgba.size());
#else
    if (!decode_memory(bytes.data(), bytes.size(), out)) return false;
    return true;
#endif
    out = std::move(image);
    return true;
}

bool CoverArt::load(const Request& request, std::shared_ptr<const CoverImage>& out)
{
    out.reset();
    if (request.art && !request.art->empty() && decode_memory(request.art->data(), request.art->size(), out)) return true;
    if (!request.file.empty()) {
        const std::filesystem::path file = platform::path(request.file);
        std::filesystem::path picture;
        std::vector<uint8_t> bytes;
        if (folder_picture(file, picture) && read_file(picture, bytes) && decode_memory(bytes.data(), bytes.size(), out)) return true;
        if (embedded_picture(file, bytes) && decode_memory(bytes.data(), bytes.size(), out)) return true;
    }
    if (!request.youtube.empty() && youtube_picture(request.youtube, out)) return true;
    return false;
}

void CoverArt::worker()
{
    // Lower scheduling priority so cover decoding never preempts game/render threads.
    setpriority(PRIO_PROCESS, 0, 19);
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
        const std::string cache_key = (!request.art && !request.file.empty())
            ? platform::narrow(request.file) : request.key;
        bool cache_hit = false;
        if (auto it = mem_.find(cache_key); it != mem_.end()) {
            image = it->second;
            cache_hit = true;
        } else {
            const bool ok = load(request, image);
            if (log_) {
                if (ok && image) log_("cover: %dx%d (%zu RGBA, %zu encoded) for %s", image->w, image->h,
                                      image->rgba.size(), image->encoded.size(),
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
            if (!cache_hit && !cache_key.empty()) {
                if (mem_.size() >= 64) mem_.clear();
                mem_[cache_key] = image; // cache both hits and misses for local files
            }
        }
    }
}

std::shared_ptr<const CoverImage> CoverArt::tick(const std::string& key, const std::wstring& file,
                                                 const std::shared_ptr<const std::vector<uint8_t>>& art,
                                                 const std::string& what, bool* ready,
                                                 const std::string& youtube)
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
            want_ = Request{key, file, art, what, youtube};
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

bool cover_square(const std::vector<uint8_t>& picture, int side, float tall, std::vector<uint8_t>& rgba)
{
#if CUSTOM_RADIO_HAVE_GDK_PIXBUF
    return decode_square_rgba(picture.data(), picture.size(), side, tall, rgba);
#else
    (void)picture; (void)side; (void)tall; (void)rgba;
    return false;
#endif
}

bool cover_square_file(const std::wstring& file, int side, float tall, std::vector<uint8_t>& rgba)
{
    std::vector<uint8_t> bytes;
    if (!read_file(platform::path(file), bytes)) return false;
    return cover_square(bytes, side, tall, rgba);
}

bool song_cover_square(const std::wstring& song_file, int side, bool folder_first, std::vector<uint8_t>& rgba)
{
    (void)folder_first;
#if CUSTOM_RADIO_HAVE_GDK_PIXBUF
    const std::filesystem::path file = platform::path(song_file);
    std::vector<uint8_t> bytes;
    auto from_folder = [&] {
        std::filesystem::path picture;
        return folder_picture(file, picture) && read_file(picture, bytes) &&
               decode_square_rgba(bytes.data(), bytes.size(), side, 1.0f, rgba);
    };
    auto from_tags = [&] {
        return embedded_picture(file, bytes) && decode_square_rgba(bytes.data(), bytes.size(), side, 1.0f, rgba);
    };
    return folder_first ? from_folder() || from_tags() : from_tags() || from_folder();
#else
    (void)song_file; (void)side; (void)rgba;
    return false;
#endif
}

std::vector<uint8_t> encode_square_jpeg(const std::vector<uint8_t>& rgba, int side, int quality)
{
#if CUSTOM_RADIO_HAVE_GDK_PIXBUF
    if (side <= 0 || rgba.size() != static_cast<size_t>(side) * side * 4) return {};
    GdkPixbuf* pixbuf = gdk_pixbuf_new_from_data(rgba.data(), GDK_COLORSPACE_RGB, TRUE, 8,
                                                 side, side, side * 4, nullptr, nullptr);
    if (!pixbuf) return {};
    char q[8];
    std::snprintf(q, sizeof q, "%d", std::clamp(quality, 1, 100));
    char key_quality[] = "quality";
    char* keys[] = {key_quality, nullptr};
    char* values[] = {q, nullptr};
    gchar* buffer = nullptr;
    gsize size = 0;
    GError* error = nullptr;
    const bool ok = gdk_pixbuf_save_to_bufferv(pixbuf, &buffer, &size, "jpeg", keys, values, &error);
    if (error) g_error_free(error);
    g_object_unref(pixbuf);
    if (!ok || !buffer || !size) {
        if (buffer) g_free(buffer);
        return {};
    }
    std::vector<uint8_t> jpeg(reinterpret_cast<const uint8_t*>(buffer),
                              reinterpret_cast<const uint8_t*>(buffer) + size);
    g_free(buffer);
    return jpeg;
#else
    (void)rgba; (void)side; (void)quality;
    return {};
#endif
}

} // namespace fm
