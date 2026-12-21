// Native FFmpeg decode, exact seek, UTF-8 paths, metadata and open-unlink checks on the real fixtures.
#include "../src/mf_audio.hpp"
#include "../src/platform/base.hpp"
#include "../src/share_open.h"
#include "../src/shell_tags.hpp"
#include "../src/tags.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("  FAIL: "); std::printf(__VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

std::wstring wide_path(const fs::path& path) { return fm::platform::path_text(path); }

std::vector<int16_t> decode_all(fm::MfAudioFile& file, unsigned channels)
{
    std::vector<int16_t> pcm, block(4096 * channels);
    for (size_t frames; (frames = file.read(block.data(), 4096)) != 0;)
        pcm.insert(pcm.end(), block.begin(), block.begin() + static_cast<ptrdiff_t>(frames * channels));
    return pcm;
}

struct Fixture {
    const char* name;
    unsigned rate, channels;
    double seconds;
    bool exact_pcm = false;   // compressed decoders need priming, so only their positions are comparable
};

void test_fixture(const fs::path& dir, const Fixture& fixture)
{
    std::printf("%s\n", fixture.name);
    fm::MfAudioFile file;
    CHECK(file.open(wide_path(dir / fixture.name)), "open");
    CHECK(file.rate() == fixture.rate, "rate %u, expected %u", file.rate(), fixture.rate);
    CHECK(file.channels() == fixture.channels, "channels %u, expected %u", file.channels(), fixture.channels);
    const double length = file.rate() ? static_cast<double>(file.length()) / file.rate() : 0.0;
    std::printf("  %u Hz, %u ch, %.3f s container length\n", file.rate(), file.channels(), length);
    CHECK(std::fabs(length - fixture.seconds) < 0.1, "reported length %.3f", length);
    if (!file.rate() || !file.channels()) return;

    const std::vector<int16_t> baseline = decode_all(file, file.channels());
    const size_t total = baseline.size() / file.channels();
    std::printf("  decoded %zu frames (%.3f s)\n", total, static_cast<double>(total) / file.rate());
    CHECK(std::fabs(static_cast<double>(total) / file.rate() - fixture.seconds) < 0.1,
          "decoded length %zu", total);
    CHECK(file.length() == total, "exact EOF length %llu, decoded %zu",
          static_cast<unsigned long long>(file.length()), total);
    if (total < 64) { CHECK(false, "too little decoded audio"); return; }

    const uint64_t targets[] = {0, total / 3, total / 3 + 17, total / 2, total - 37};
    std::vector<int16_t> got;
    for (const uint64_t target : targets) {
        CHECK(file.seek(target), "seek to frame %llu", static_cast<unsigned long long>(target));
        const size_t wanted = static_cast<size_t>(std::min<uint64_t>(4096, total - target));
        got.resize(wanted * file.channels());
        const size_t frames = file.read(got.data(), wanted);
        CHECK(frames == wanted, "after seek %llu: %zu frames, expected %zu",
              static_cast<unsigned long long>(target), frames, wanted);
        const auto expected = baseline.begin() + static_cast<ptrdiff_t>(target * file.channels());
        if (fixture.exact_pcm)
            CHECK(frames == wanted && std::equal(got.begin(), got.begin() + static_cast<ptrdiff_t>(frames * file.channels()), expected),
                  "PCM mismatch at exact frame %llu", static_cast<unsigned long long>(target));
    }
    CHECK(file.length() == total, "EOF length after final seek %llu, decoded %zu",
          static_cast<unsigned long long>(file.length()), total);
    CHECK(file.seek(total), "seek to decoded end");
    int16_t last[2] = {};
    CHECK(file.read(last, 1) == 0, "decoded end must produce no frame");
    CHECK(file.seek(0), "seek back to zero");
    const std::vector<int16_t> again = decode_all(file, file.channels());
    if (fixture.exact_pcm) CHECK(again == baseline, "full PCM mismatch after seek back to zero");
    else CHECK(again.size() == baseline.size(), "length after seek back to zero");
}

void put16(std::ostream& out, uint16_t value)
{
    const char bytes[] = {static_cast<char>(value), static_cast<char>(value >> 8)};
    out.write(bytes, 2);
}
void put32(std::ostream& out, uint32_t value)
{
    const char bytes[] = {static_cast<char>(value), static_cast<char>(value >> 8),
                          static_cast<char>(value >> 16), static_cast<char>(value >> 24)};
    out.write(bytes, 4);
}

void test_exact_wav()
{
    const fs::path path = fs::temp_directory_path() / "pengvin-native-exact.wav";
    constexpr uint32_t rate = 48000, channels = 2, frames = 12000;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write("RIFF", 4); put32(out, 36 + frames * channels * 2); out.write("WAVEfmt ", 8);
    put32(out, 16); put16(out, 1); put16(out, channels); put32(out, rate);
    put32(out, rate * channels * 2); put16(out, channels * 2); put16(out, 16);
    out.write("data", 4); put32(out, frames * channels * 2);
    for (uint32_t i = 0; i < frames; ++i) {
        put16(out, static_cast<uint16_t>((i * 37) % 60000));
        put16(out, static_cast<uint16_t>((i * 53 + 1000) % 60000));
    }
    out.close();
    const std::string name = path.filename().string();
    test_fixture(path.parent_path(), {name.c_str(), rate, channels, 0.25, true});
    std::error_code ec;
    fs::remove(path, ec);
}

void test_metadata(const fs::path& dir)
{
    std::printf("metadata and tag parsers\n");
    std::string title, artist;
    double seconds = 0;
    CHECK(fm::shell_tags(wide_path(dir / "stereo-44k.wma"), title, artist, seconds), "WMA metadata open");
    CHECK(title == "Wma Song" && artist == "Wma Band", "WMA tags: '%s' / '%s'", title.c_str(), artist.c_str());
    CHECK(std::fabs(seconds - 4.0) < 0.1, "WMA duration %.3f", seconds);

    FILE* fp = fm_wfopen_shared(wide_path(dir / "replaygain.m4a").c_str());
    CHECK(fp != nullptr, "open ReplayGain file");
    fm::TrackTags tags;
    if (fp) { fm::read_tags(fp, tags); std::fclose(fp); }
    CHECK(tags.title == "Mp4 Song" && tags.artist == "Mp4 Band", "M4A title/artist");
    CHECK(std::fabs(tags.rg_track + 3.5f) < 0.01f && std::fabs(tags.rg_album - 1.25f) < 0.01f,
          "ReplayGain %.3f / %.3f", tags.rg_track, tags.rg_album);
}

void test_unicode_unlink(const fs::path& dir)
{
    std::printf("UTF-8 path and unlink while open\n");
    const fs::path copy = fs::temp_directory_path() / "pengvin native \xe2\x99\xab.m4a";
    std::error_code ec;
    fs::copy_file(dir / "stereo-44k.m4a", copy, fs::copy_options::overwrite_existing, ec);
    CHECK(!ec, "copy Unicode fixture: %s", ec.message().c_str());
    if (ec) return;

    fm::MfAudioFile file;
    CHECK(file.open(wide_path(copy)), "open Unicode path");
    fs::remove(copy, ec);
    CHECK(!ec, "unlink open decoder: %s", ec.message().c_str());
    const std::vector<int16_t> pcm = decode_all(file, file.channels());
    CHECK(pcm.size() / 2 > 160000, "decode after unlink (%zu frames)", pcm.size() / 2);

    fs::copy_file(dir / "stereo-44k.m4a", copy, fs::copy_options::overwrite_existing, ec);
    FILE* fp = fm_wfopen_shared(wide_path(copy).c_str());
    CHECK(fp != nullptr, "shared open Unicode path");
    fs::remove(copy, ec);
    CHECK(!ec, "unlink shared FILE: %s", ec.message().c_str());
    if (fp) {
        char bytes[4096];
        size_t total = 0;
        for (size_t n; (n = std::fread(bytes, 1, sizeof bytes, fp)) != 0;) total += n;
        CHECK(total > 40000, "shared FILE read after unlink (%zu)", total);
        std::fclose(fp);
    }
    CHECK(!fs::exists(copy), "Unicode temporary file cleaned up");
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) { std::printf("usage: native_engine_audio_test <fixture directory>\n"); return 2; }
    const fs::path dir = fs::path(argv[1]);
    test_fixture(dir, {"stereo-44k.m4a", 44100, 2, 4.0});
    test_fixture(dir, {"mono-video-48k.mp4", 48000, 1, 4.0});
    test_fixture(dir, {"surround-51.m4a", 48000, 2, 2.0});
    test_fixture(dir, {"stereo-44k.wma", 44100, 2, 4.0});
    test_exact_wav();
    test_metadata(dir);
    test_unicode_unlink(dir);
    fm::MfAudioFile missing;
    CHECK(!missing.open(wide_path(dir / "does-not-exist.m4a")), "missing input must not open");
    std::printf(failures ? "%d native engine check(s) failed\n" : "all native engine audio checks passed\n", failures);
    return failures ? 1 : 0;
}
