// SPDX-License-Identifier: GPL-3.0-or-later
#include "spotify_radio.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>

namespace {
void check(bool value, const char* what) {
    if (!value) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}
struct Sink {
    std::atomic<uint64_t> samples{0};
    std::atomic<uint64_t> loud{0};
    std::atomic<uint64_t> flushes{0};
};
size_t write(void* ctx, const float* data, size_t len) {
    auto* sink = static_cast<Sink*>(ctx);
    uint64_t loud = 0;
    for (size_t i = 0; i < len; ++i)
        if (std::fabs(data[i]) > 0.0005f) ++loud;
    sink->samples.fetch_add(len, std::memory_order_relaxed);
    sink->loud.fetch_add(loud, std::memory_order_relaxed);
    return len;
}
void flush(void* ctx) { static_cast<Sink*>(ctx)->flushes.fetch_add(1, std::memory_order_relaxed); }

int run(const std::string& cmd) { return std::system(cmd.c_str()); }

bool plain(const std::filesystem::path& path, double hz, double seconds) {
    const std::string cmd = "ffmpeg -nostdin -hide_banner -loglevel error -y -f lavfi -i \"sine=frequency=" +
        std::to_string(hz) + ":duration=" + std::to_string(seconds) + "\" -ac 2 -ar 48000 \"" +
        path.string() + "\"";
    return run(cmd) == 0;
}
bool tone(const std::filesystem::path& path, const char* title, const char* artist, double hz, double seconds) {
    const std::string cmd = "ffmpeg -nostdin -hide_banner -loglevel error -y -f lavfi -i \"sine=frequency=" +
        std::to_string(hz) + ":duration=" + std::to_string(seconds) + "\" -ac 2 -ar 48000" +
        " -metadata title=\"" + title + "\" -metadata artist=\"" + artist + "\" \"" + path.string() + "\"";
    return run(cmd) == 0;
}
// An MP3 with title/artist tags plus an attached picture whose stream title is
// "cover" — the stream tag that used to overwrite the track title.
bool tagged(const std::filesystem::path& path, const std::filesystem::path& cover, double hz, double seconds) {
    const std::string image = "ffmpeg -nostdin -hide_banner -loglevel error -y -f lavfi -i \"color=c=red:s=64x64\" "
        "-frames:v 1 \"" + cover.string() + "\"";
    if (run(image) != 0) return false;
    const std::string cmd = "ffmpeg -nostdin -hide_banner -loglevel error -y -f lavfi -i \"sine=frequency=" +
        std::to_string(hz) + ":duration=" + std::to_string(seconds) + "\" -i \"" + cover.string() + "\"" +
        " -map 0:a -map 1:v -c:a libmp3lame -b:a 128k -c:v copy -disposition:v attached_pic" +
        " -metadata title=\"Tagged Song\" -metadata artist=\"Tag Artist\" -metadata:s:v title=\"cover\"" +
        " \"" + path.string() + "\"";
    return run(cmd) == 0;
}
void publish(sr_runtime* rt, bool powered = true) {
    sr_state state{};
    state.size = sizeof state;
    state.abi = SR_ABI;
    state.flags = SR_VALID | SR_SELECTED | SR_FOCUSED | SR_WHEEL | (powered ? SR_POWERED : 0u);
    state.timestamp_ns = spotify_radio_now();
    state.source = {0, 0, 0};
    state.listener = {0, 0, 0};
    state.camera = {1, 0, 0};
    state.camera_right = {1, 0, 0};
    state.receiver_volume = 1.f;
    state.radio_volume = 1.f;
    spotify_radio_publish(rt, &state);
}
sr_info info(sr_runtime* rt) {
    sr_info out{};
    out.size = sizeof out;
    out.abi = SR_ABI;
    spotify_radio_info(rt, &out);
    return out;
}
bool waitFor(sr_runtime* rt, const std::string& title, uint64_t millis) {
    const auto deadline = spotify_radio_now() + millis * 1000000ull;
    while (spotify_radio_now() < deadline) {
        publish(rt);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (std::string(info(rt).title) == title) return true;
    }
    return false;
}
bool waitArtwork(sr_runtime* rt, std::string& bytes, uint64_t millis) {
    const auto deadline = spotify_radio_now() + millis * 1000000ull;
    while (spotify_radio_now() < deadline) {
        publish(rt);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto current = info(rt);
        const size_t n = spotify_radio_artwork(rt, current.artwork_revision, nullptr, 0);
        if (n > 100) {
            bytes.resize(n);
            if (spotify_radio_artwork(rt, current.artwork_revision,
                                      reinterpret_cast<unsigned char*>(bytes.data()), n) == n)
                return true;
        }
    }
    return false;
}
void writeConfig(const std::filesystem::path& data, const std::filesystem::path& music, bool shuffle) {
    std::ofstream out(data / "config.ini", std::ios::trunc);
    out << "source = local\nmusic_dir = " << music.string() << "\nshuffle = "
        << (shuffle ? "true" : "false") << "\nrepeat = all\n";
}
bool runFirstRuntime(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    const fs::path music = root / "music", data = root / "data";
    fs::create_directories(music);
    fs::create_directories(data);
    check(tone(music / "01-alpha.wav", "Alpha Song", "Tester", 440, 0.5), "generate alpha");
    check(tagged(music / "02 tagged song.mp3", root / "cover.jpg", 550, 0.5), "generate tagged mp3");
    check(tone(music / "03-gamma.wav", "Gamma Song", "Artist Three", 660, 0.5), "generate gamma");
    check(plain(music / "04-plain.wav", 770, 0.5), "generate untagged file");
    writeConfig(data, music, false);
    Sink sink;
    sr_output output{&sink, write, flush};
    char error[256]{};
    sr_runtime* rt = spotify_radio_create(data.c_str(), &output, error, sizeof error);
    check(rt != nullptr, error[0] ? error : "runtime create failed");

    check(waitFor(rt, "Alpha Song", 2500), "first local track plays and publishes tag title");
    const auto first = info(rt);
    check(std::string(first.artist) == "Tester", "artist tag published");
    check(first.playing != 0, "playing flag reported");
    uint64_t deadline = spotify_radio_now() + 2000000000ull;
    while (spotify_radio_now() < deadline && sink.loud.load() < 2000) {
        publish(rt);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(sink.loud.load() >= 2000, "local audio is written through the spatial output");
    check(info(rt).rendered_frames > 0, "rendered frames counted");

    publish(rt);
    check(spotify_radio_command(rt, SR_NEXT) == 0, "next command accepted");
    check(waitFor(rt, "Tagged Song", 1500), "format title tag wins over attached-picture stream tag");
    check(std::string(info(rt).artist) == "Tag Artist", "tagged artist published");
    std::string artwork;
    check(waitArtwork(rt, artwork, 3000), "embedded cover extracted and published");
    const auto* bytes = reinterpret_cast<const unsigned char*>(artwork.data());
    const bool jpeg = artwork.size() >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff;
    const bool png = artwork.size() >= 8 && !std::memcmp(bytes, "\x89PNG\r\n\x1a\n", 8);
    check(jpeg || png, "published artwork is a decodable image");

    check(waitFor(rt, "Gamma Song", 2500), "track end advances to the third track");
    check(waitFor(rt, "04-plain", 2500), "untagged file falls back to its filename");
    check(std::string(info(rt).artist).empty(), "untagged file has no artist");
    spotify_radio_destroy(rt);
    return true;
}
bool runShuffleRuntime(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    const fs::path music = root / "shuffle-music", data = root / "shuffle-data";
    fs::create_directories(music);
    fs::create_directories(data);
    check(tone(music / "01-one.wav", "One", "", 330, 1.2), "generate one");
    check(tone(music / "02-two.wav", "Two", "", 440, 1.2), "generate two");
    check(tone(music / "03-three.wav", "Three", "", 550, 1.2), "generate three");
    writeConfig(data, music, true);
    Sink sink;
    sr_output output{&sink, write, flush};
    char error[256]{};
    sr_runtime* rt = spotify_radio_create(data.c_str(), &output, error, sizeof error);
    check(rt != nullptr, error[0] ? error : "shuffle runtime create failed");
    {
        const auto waitDeadline = spotify_radio_now() + 2500000000ull;
        while (spotify_radio_now() < waitDeadline) {
            publish(rt);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (info(rt).title[0] != 0) break;
        }
    }
    std::set<std::string> seen;
    seen.insert(info(rt).title);
    for (int n = 0; n < 2; ++n) {
        const std::string previous = info(rt).title;
        publish(rt);
        check(spotify_radio_command(rt, SR_NEXT) == 0, "shuffled next accepted");
        bool changed = false;
        const auto spinUntil = spotify_radio_now() + 800000000ull;
        while (spotify_radio_now() < spinUntil) {
            publish(rt);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const std::string title = info(rt).title;
            if (!title.empty() && title != previous) { changed = true; break; }
        }
        check(changed, "shuffle next changes track");
        seen.insert(info(rt).title);
    }
    check(seen.size() == 3, "shuffle visits every track once before repeating");
    spotify_radio_destroy(rt);
    return true;
}
}

int main() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / ("custom-radio-test-" + std::to_string(getpid()));
    fs::remove_all(root, ec);
    fs::create_directories(root);
    runFirstRuntime(root);
    runShuffleRuntime(root);
    fs::remove_all(root, ec);
    std::printf("local test passed\n");
    return 0;
}
