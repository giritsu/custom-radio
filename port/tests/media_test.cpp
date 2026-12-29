#include "../src/linux_bridge.hpp"
#include "../src/cover_art.hpp"
#include "../src/lyrics.hpp"
#include "../src/platform/base.hpp"
#include "../src/platform/media_lrc.hpp"
#include "../src/platform/media_mpris.hpp"
#include "../src/spotify_selection.hpp"

#include <gdk-pixbuf/gdk-pixbuf.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fm { void game_feed_push(const int16_t*, size_t, unsigned, float) {} }
namespace fs = std::filesystem;
namespace { int failures = 0; }
#define CHECK(value) do { if (!(value)) { std::cerr << "FAIL line " << __LINE__ << ": " #value "\n"; ++failures; } } while (0)

std::string lyric_hash(const std::string& value)
{
    uint64_t hash = 1469598103934665603ull;
    for (unsigned char c : value) { hash ^= c; hash *= 1099511628211ull; }
    char text[17];
    std::snprintf(text, sizeof text, "%016llX", static_cast<unsigned long long>(hash));
    return text;
}

template<class F> bool until(F predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

void bridge_test(const fs::path& root)
{
    CHECK(sizeof(fm::BridgeControl) == 688);
    CHECK(sizeof(fm::BridgeSound) == 64 + fm::kBridgeFrames * 8);
    fm::BridgeFile first, second;
    auto* control = static_cast<fm::BridgeControl*>(first.open(root / "control.bin", sizeof(fm::BridgeControl)));
    CHECK(control && first.size() == sizeof(fm::BridgeControl));
    CHECK(fs::file_size(root / "control.bin") == sizeof(fm::BridgeControl));
    auto* mirror = static_cast<fm::BridgeControl*>(second.open(root / "control.bin", sizeof(fm::BridgeControl)));
    CHECK(mirror && mirror != control);
    if (!control || !mirror) return;
    control->magic = fm::kBridgeMagic;
    fm::bridge_store(control->session, 12345);
    CHECK(fm::bridge_load(mirror->session) == 12345);

    std::atomic<bool> done{false}, bad{false};
    std::thread writer([&] {
        for (unsigned i = 1; i <= 20000 && !bad.load(); ++i) {
            fm::bridge_store(control->state_seq, i * 2 - 1);
            control->found = i & 1;
            control->playing = (i / 2) & 1;
            std::snprintf(control->title, sizeof control->title, "track-%05u", i);
            fm::bridge_store(control->state_seq, i * 2);
        }
        fm::bridge_store(control->closing, 1);
        done = true;
    });
    while (!done.load()) {
        const uint32_t before = fm::bridge_load(mirror->state_seq);
        if (before & 1) continue;
        const uint32_t found = mirror->found, playing = mirror->playing;
        char title[256];
        std::copy_n(mirror->title, sizeof title, title);
        const uint32_t after = fm::bridge_load(mirror->state_seq);
        if (before != after || !(before & 1) || !before) continue;
        unsigned index = 0;
        if (std::sscanf(title, "track-%05u", &index) != 1 || index * 2 != before ||
            found != (index & 1) || playing != ((index / 2) & 1)) bad = true;
    }
    writer.join();
    CHECK(!bad.load());
    CHECK(fm::bridge_load(mirror->closing) == 1);
    const bool mirror_valid = second.valid();
    first.close();                         // cancelled owner teardown must not invalidate another mapping
    CHECK(mirror_valid && second.valid() && fm::bridge_load(mirror->session) == 12345);
    second.close();
    CHECK(!second.valid() && second.size() == 0);
    CHECK(static_cast<fm::BridgeSound*>(first.open(root / "sound.bin", sizeof(fm::BridgeSound))) != nullptr);
    CHECK(fs::file_size(root / "sound.bin") == sizeof(fm::BridgeSound));
}

void lyrics_test(const fs::path& root)
{
    double stamp = 0;
    CHECK(fm::platform::parse_lrc_stamp("01:02.25", stamp) && std::fabs(stamp - 62.25) < 1e-9);
    CHECK(fm::platform::parse_lrc_stamp("1:02:03.004", stamp) && std::fabs(stamp - 3723.004) < 1e-9);
    CHECK(!fm::platform::parse_lrc_stamp("00:61.0", stamp));
    CHECK(!fm::platform::parse_lrc_stamp("ar:12.0", stamp));
    const std::string lrc = "\xEF\xBB\xBF[00:00.50][00:01.25]First <00:00.70>word\n[offset:250]\n[00:03.00]Shifted\n";
    const auto lines = fm::platform::parse_lrc(lrc);
    CHECK(lines.size() == 3);
    if (lines.size() == 3) {
        CHECK(std::fabs(lines[0].t - 0.5) < 1e-9 && lines[0].text == "First word");
        CHECK(std::fabs(lines[1].t - 1.25) < 1e-9);
        CHECK(std::fabs(lines[2].t - 2.75) < 1e-9 && lines[2].text == "Shifted");
    }

    fs::create_directories(root / "lyrics");
    const std::string key = std::string("Fixture Song") + '\x1f' + "Fixture Artist" + '\x1f' + "180";
    std::ofstream(root / "lyrics" / (lyric_hash(key) + ".lrc"), std::ios::binary) << "[00:01.00]Cached line\n";
    fm::Lyrics lyrics;
    lyrics.start(nullptr, fm::platform::path_text(root));
    CHECK(lyrics.tick("Fixture Song", "Fixture Artist", 180, 0.5).empty());
    CHECK(until([&] { return lyrics.tick("Fixture Song", "Fixture Artist", 180, 1.5) == "Cached line"; }));
    lyrics.stop();
}

void media_identity_test()
{
    fm::platform::MediaTrack spotify;
    spotify.url = "https://open.spotify.com/track/abc";
    fm::platform::MediaTrack apple;
    apple.artwork = "https://is1-ssl.mzstatic.com/image/thumb/Music/art.jpg";
    fm::platform::MediaTrack tidal;
    tidal.url = "https://listen.tidal.com/track/42";
    CHECK(fm::platform::media_player_kind(1, "org.mpris.MediaPlayer2.spotify", spotify) == 1);
    CHECK(fm::platform::media_player_kind(2, "org.mpris.MediaPlayer2.cider", apple) == 1);
    CHECK(fm::platform::media_player_kind(3, "org.mpris.MediaPlayer2.tidal-hifi", tidal) == 1);
    CHECK(fm::platform::media_player_kind(1, "org.mpris.MediaPlayer2.chromium.instance1", spotify) == 2);
    CHECK(fm::platform::media_player_kind(2, "org.mpris.MediaPlayer2.chromium.instance1", apple) == 2);
    CHECK(fm::platform::media_player_kind(3, "org.mpris.MediaPlayer2.chromium.instance1", tidal) == 2);
    CHECK(fm::platform::media_player_kind(1, "org.mpris.MediaPlayer2.chromium.instance1", apple) == 0);
    CHECK(fm::platform::media_player_kind(3, "org.mpris.MediaPlayer2.chromium.instance1", spotify) == 0);
    CHECK(fm::platform::media_player_kind(1, "org.mpris.MediaPlayer2.cider", apple) == 0);

    // Media app (#113): any other MPRIS player or browser tab, never the three with their own source.
    fm::platform::MediaTrack other;
    CHECK(fm::platform::media_player_kind(4, "org.mpris.MediaPlayer2.vlc", other) == 1);
    CHECK(fm::platform::media_player_kind(4, "org.mpris.MediaPlayer2.chromium.instance1", other) == 1);
    CHECK(fm::platform::media_player_kind(4, "org.mpris.MediaPlayer2.spotify", spotify) == 0);
    CHECK(fm::platform::media_player_kind(4, "org.mpris.MediaPlayer2.tidal-hifi", tidal) == 0);
    CHECK(fm::platform::media_target_name(4) == "Media app");

    // The selection word carries a 3-bit target so the fourth app fits; it never launches for Media app.
    fm::SpotifySelection selection;
    const uint32_t media_word = selection.select(4);
    CHECK(fm::SpotifySelection::target(media_word) == 4);
    CHECK(fm::SpotifySelection::player(media_word) == "auto");
    CHECK(!fm::SpotifySelection::launch(media_word));
    CHECK(!fm::SpotifySelection::should_launch(media_word, true, false));
    const uint32_t spotify_word = selection.select(1);
    CHECK(fm::SpotifySelection::target(spotify_word) == 1);
    CHECK(fm::SpotifySelection::player(spotify_word) == "auto");
    CHECK(fm::SpotifySelection::launch(spotify_word));
    CHECK(spotify_word != media_word);
}

void cover_test(const fs::path& root)
{
    // Valid 1x1 RGBA PNG, decoded entirely in memory.
    static const uint8_t encoded[] = {
        0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,
        0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x08,0x04,0x00,0x00,0x00,0xb5,0x1c,0x0c,
        0x02,0x00,0x00,0x00,0x0b,0x49,0x44,0x41,0x54,0x78,0xda,0x63,0x64,0xf8,0x0f,0x00,
        0x01,0x05,0x01,0x01,0x27,0x18,0xe3,0x66,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,
        0xae,0x42,0x60,0x82
    };
    auto bytes = std::make_shared<const std::vector<uint8_t>>(std::begin(encoded), std::end(encoded));
    fm::CoverArt covers;
    covers.start(nullptr);
    std::shared_ptr<const fm::CoverImage> image;
    CHECK(until([&] { image = covers.tick("one-pixel", {}, bytes); return image != nullptr; }));
    CHECK(image && image->w == 192 && image->h == 192 && image->rgba.size() == 192 * 192 * 4);
    covers.stop();

    // A letterboxed picture (YouTube thumbnail: bars above and below) cuts to the middle
    // square of the picture area (#171): rows 0 and 3 are red bars, rows 1 and 2 are green.
    GdkPixbuf* pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, 4, 4);
    CHECK(pixbuf != nullptr);
    if (pixbuf) {
        guchar* pixels = gdk_pixbuf_get_pixels(pixbuf);
        const int stride = gdk_pixbuf_get_rowstride(pixbuf);
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                guchar* pixel = pixels + y * stride + x * 4;
                const bool bar = y == 0 || y == 3;
                pixel[0] = bar ? 255 : 0;
                pixel[1] = bar ? 0 : 255;
                pixel[2] = 0;
                pixel[3] = 255;
            }
        gchar* png = nullptr;
        gsize png_size = 0;
        GError* error = nullptr;
        const bool saved = gdk_pixbuf_save_to_bufferv(pixbuf, &png, &png_size, "png", nullptr, nullptr, &error);
        if (error) g_error_free(error);
        g_object_unref(pixbuf);
        CHECK(saved && png && png_size > 0);
        if (saved && png) {
            {
                std::ofstream cover_file(root / "cover.png", std::ios::binary | std::ios::trunc);
                cover_file.write(png, static_cast<std::streamsize>(png_size));
                CHECK(cover_file.good());
            }
            // A cached YouTube thumbnail (cache/covers/<id>.jpg) needs no network for this test.
            fs::create_directories(root / "covers");
            {
                std::ofstream cached_file(root / "covers" / "ABCDEFGHIJK.jpg", std::ios::binary | std::ios::trunc);
                cached_file.write(png, static_cast<std::streamsize>(png_size));
                CHECK(cached_file.good());
            }
            const std::vector<uint8_t> picture(reinterpret_cast<const uint8_t*>(png),
                                               reinterpret_cast<const uint8_t*>(png) + png_size);
            g_free(png);
            std::vector<uint8_t> square;
            CHECK(fm::cover_square(picture, 2, 0.5f, square));
            CHECK(square.size() == 2 * 2 * 4);
            for (size_t pixel = 0; pixel + 3 < square.size(); pixel += 4) {
                CHECK(square[pixel] == 0 && square[pixel + 1] == 255 && square[pixel + 2] == 0 && square[pixel + 3] == 255);
            }
            const auto jpeg = fm::encode_square_jpeg(square, 2);
            CHECK(jpeg.size() > 3 && jpeg[0] == 0xFF && jpeg[1] == 0xD8 && jpeg[2] == 0xFF);
            // The generated station logo comes from the first song's folder picture.
            const fs::path song = root / "song.mp3";
            std::ofstream(song, std::ios::binary) << "not audio";
            std::vector<uint8_t> from_song;
            CHECK(fm::song_cover_square(fm::platform::path_text(song), 2, true, from_song));
            CHECK(from_song.size() == 2 * 2 * 4);
            CHECK(from_song != square);   // the whole cover (tall = 1), not the letterbox crop
        }
    }

    // A YouTube song with no picture of its own uses its video's cached thumbnail, cropped to the
    // picture area (tall = 0.75): the center is green, never the red letterbox bars (#171).
    fm::CoverArt thumbs;
    thumbs.set_covers_dir(fm::platform::path_text(root / "covers"));
    thumbs.start(nullptr);
    std::shared_ptr<const fm::CoverImage> thumb;
    CHECK(until([&] {
        bool ready = false;
        thumb = thumbs.tick("yt-thumb", {}, {}, "YT song", &ready, "ABCDEFGHIJK");
        return ready;
    }));
    CHECK(thumb && thumb->w == 192 && thumb->h == 192 && thumb->rgba.size() == 192 * 192 * 4);
    if (thumb && thumb->rgba.size() == 192 * 192 * 4) {
        const size_t center = (96 * 192 + 96) * 4;
        CHECK(thumb->rgba[center] == 0 && thumb->rgba[center + 1] == 255);
    }
    thumbs.stop();
}

int main(int argc, char** argv)
{
    const fs::path root = argc > 1 ? argv[1] : fs::temp_directory_path() / "custom-radio-media-test";
    fs::remove_all(root);
    fs::create_directories(root);
    bridge_test(root);
    lyrics_test(root);
    media_identity_test();
    cover_test(root);
    fs::remove_all(root);
    if (!failures) std::cout << "native media tests passed\n";
    return failures ? 1 : 0;
}
