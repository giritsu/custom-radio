#include "../src/server_music.hpp"
#include "../src/youtube.hpp"
#include "../src/platform/base.hpp"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <sys/stat.h>

namespace fs = std::filesystem;
namespace {
int failures = 0;
std::mutex log_mutex;
std::string log_text;
#define CHECK(value) do { if (!(value)) { std::cerr << "FAIL line " << __LINE__ << ": " #value "\n"; ++failures; } } while (0)

void log_line(const char* fmt, ...)
{
    char buffer[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof buffer, fmt, args);
    va_end(args);
    std::lock_guard<std::mutex> lock(log_mutex);
    log_text += std::string(buffer) + "\n";
}

template <typename F> bool until(F predicate, int ms = 5000)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    do { if (predicate()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    while (std::chrono::steady_clock::now() < end);
    return predicate();
}

void write_file(const fs::path& path, const std::string& data, bool exec = false)
{
    std::ofstream file(path, std::ios::binary);
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    file.close();
    if (exec) chmod(path.c_str(), 0755);
}

void le16(std::string& out, unsigned value)
{
    out.push_back(static_cast<char>(value & 255));
    out.push_back(static_cast<char>(value >> 8));
}
void le32(std::string& out, uint32_t value)
{
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(value >> (i * 8)));
}

struct Lists {
    struct Entry { int index; std::vector<fm::YtTrack> tracks; };
    std::mutex mutex;
    std::vector<Entry> entries;
    size_t size() { std::lock_guard<std::mutex> lock(mutex); return entries.size(); }
    Entry at(size_t i) { std::lock_guard<std::mutex> lock(mutex); return entries.at(i); }
};

void youtube_and_pcm(const fs::path& root)
{
    const fs::path tools = root / "tools";
    fs::create_directories(tools);
    const char* yt_dlp = R"SH(#!/bin/sh
printf '%s\n' "$@" >> "$0.argv"
out=
previous=
cloud=0
for arg in "$@"; do
    if [ "$previous" = "-o" ]; then out=$arg; fi
    case "$arg" in *soundcloud.com*) cloud=1;; esac
    previous=$arg
done
if [ -n "$out" ]; then
    file=${out%.*}
    printf 'ID3cached-audio' > "$file.mp3"
    printf 'unfinished' > "$file.part"
    exit 0
fi
if [ "$cloud" = 1 ]; then
    printf '%s' '{"title":"Cloud set","entries":[{"ie_key":"Soundcloud","id":"424242","title":"Cloud song","uploader":"Cloud artist","duration":9}]}'
else
    printf '%s' '{"title":"Local playlist","entries":[{"id":"ABCDEFGHIJK","title":"Artist - Song","channel":"Channel","duration":12},{"id":"12345678901","title":"[Private video]"}]}'
fi
exit 0
)SH";
    write_file(tools / "yt-dlp", yt_dlp, true);
    write_file(tools / "deno", "#!/bin/sh\nexit 0\n", true);

    fm::YtConfig config;
    config.dir = fm::platform::path_text(root);
    config.auto_download = false;
    config.auto_update = false;
    config.cache_mb = 1;
    Lists lists;
    fm::yt_start(&log_line, config, {"https://music.youtube.com/playlist?list=local"}, [&](int index, std::vector<fm::YtTrack> tracks) {
        std::lock_guard<std::mutex> lock(lists.mutex);
        lists.entries.push_back({index, std::move(tracks)});
    });
    CHECK(lists.size() == 0); // listing is asynchronous
    CHECK(until([&] { return lists.size() == 1; }));
    if (lists.size() == 1) {
        const auto entry = lists.at(0);
        CHECK(entry.index == 0 && entry.tracks.size() == 1);
        if (entry.tracks.size() == 1) {
            CHECK(entry.tracks[0].id == "ABCDEFGHIJK" && entry.tracks[0].title == "Song" &&
                  entry.tracks[0].artist == "Artist" && entry.tracks[0].duration == 12);
            fm::yt_prefetch({entry.tracks[0].id, "../../escape"});
            std::wstring cached;
            CHECK(until([&] { return fm::yt_cached(entry.tracks[0].id, cached); }));
            CHECK(fs::path(fm::platform::path(cached)).parent_path() == root / "cache");
            std::ifstream audio(fm::platform::path(cached), std::ios::binary);
            CHECK(std::string(std::istreambuf_iterator<char>(audio), {}) == "ID3cached-audio");
        }
    }
    CHECK(until([] { return fm::yt_tools_ready(); }));

    std::atomic<int> added{0};
    std::vector<fm::YtTrack> cloud;
    std::string cloud_name;
    fm::yt_add("https://soundcloud.com/artist/set", [&](std::vector<fm::YtTrack> tracks, std::string name) {
        cloud = std::move(tracks);
        cloud_name = std::move(name);
        ++added;
    });
    CHECK(until([&] { return added.load() == 1; }));
    CHECK(cloud.size() == 1 && cloud_name == "Cloud set" && cloud.at(0).id == "sc-424242" && cloud.at(0).artist == "Cloud artist");

    write_file(root / "cache" / "PARTIAL0001.part", "not finished");
    write_file(root / "cache" / "ZEROFILE001.mp3", "");
    std::wstring ignored;
    CHECK(!fm::yt_cached("PARTIAL0001", ignored) && !fm::yt_cached("ZEROFILE001", ignored));
    CHECK(!fm::yt_cached("../../escape", ignored));
    const std::string argv = [&] { std::ifstream f(tools / "yt-dlp.argv"); return std::string(std::istreambuf_iterator<char>(f), {}); }();
    CHECK(argv.find("https://www.youtube.com/watch?v=ABCDEFGHIJK\n") != std::string::npos);
    CHECK(!fs::exists(root / "escape.mp3"));

    fm::yt_stop();
    CHECK(!fm::yt_started() && !fm::yt_tools_ready());

    // Decode a real local WAV through the system ffmpeg; no Internet media is involved.
    std::string wav = "RIFF";
    le32(wav, 36 + 480 * 4);
    wav += "WAVEfmt ";
    le32(wav, 16);
    le16(wav, 1);
    le16(wav, 2);
    le32(wav, 48000);
    le32(wav, 48000 * 4);
    le16(wav, 4);
    le16(wav, 16);
    wav += "data";
    le32(wav, 480 * 4);
    std::vector<int16_t> samples;
    for (int i = 0; i < 480 * 2; ++i) {
        const int16_t sample = static_cast<int16_t>((i * 97) % 30000 - 15000);
        samples.push_back(sample);
        le16(wav, static_cast<unsigned>(sample));
    }
    const fs::path wave_path = root / "input.wav";
    write_file(wave_path, wav);
    fm::PcmProcess pcm;
    CHECK(pcm.start(wave_path.string(), 0, false));
    CHECK(until([&] { return pcm.ready(); }));
    std::vector<int16_t> decoded(480 * 2);
    CHECK(pcm.read(decoded.data(), 100) == 100);
    CHECK(std::equal(samples.begin(), samples.begin() + 200, decoded.begin()));
    uint64_t skip = 50;
    CHECK(pcm.discard(skip) && skip == 0);
    CHECK(pcm.read(decoded.data() + 200, 330) == 330);
    CHECK(std::equal(samples.begin() + 300, samples.end(), decoded.begin() + 200));
    pcm.stop();

    // Live streams (#112) decode through the same ffmpeg pipe with ready_stream().
    {
        fm::PcmProcess live;
        CHECK(live.start(wave_path.string(), 0, false, false, true));
        CHECK(until([&] { return live.ready_stream(48000 / 20); }));
        std::vector<int16_t> first(100 * 2);   // 100 stereo frames = 200 int16 samples
        CHECK(live.read(first.data(), 100) == 100);
        CHECK(std::equal(samples.begin(), samples.begin() + 200, first.begin()));
        live.stop();
    }

    // No-sound diagnostics (#147): ffmpeg's exit code and error text reach the log.
    write_file(tools / "ffmpeg", "#!/bin/sh\necho 'boom: bad audio' >&2\nexit 3\n", true);
    {
        fm::yt_start(&log_line, config, {}, [](int, std::vector<fm::YtTrack>) {});
        CHECK(until([] { return fm::yt_tools_ready(); }));
        fm::PcmProcess bad;
        CHECK(bad.start(wave_path.string(), 0, false));
        CHECK(until([&] { return bad.ready(); }));
        int16_t scratch[8] = {};
        CHECK(bad.read(scratch, 8) == 0);
        bad.stop();
    }
    CHECK(log_text.find("ffmpeg gave no sound (exit code 3): boom: bad audio") != std::string::npos);
    fm::yt_stop();
}

void server_cache(const fs::path& root)
{
    const fs::path dir = root / "generic-cache";
    fs::create_directories(dir);
    const fs::path old = dir / "old.mp3";
    write_file(old, "x");
    std::error_code ec;
    fs::resize_file(old, 300ull << 20, ec); // sparse: LRU coverage without heavy test I/O
    CHECK(!ec);
    write_file(dir / "partial.mp3.download", "unfinished");
    write_file(dir / "zero.mp3", "");

    fm::SongCache cache("test-");
    cache.start(&log_line, fm::platform::path_text(dir), 1, [](const std::string& id, const std::wstring& path) {
        if (id == "test-empty") return std::string(".mp3");
        std::ofstream file(fm::platform::path(path), std::ios::binary);
        file << "new audio";
        file.close();
        return file ? std::string(".mp3") : std::string();
    });
    std::wstring path;
    CHECK(!cache.cached("test-partial", path) && !cache.cached("test-zero", path));
    cache.fetch_now("test-new");
    CHECK(until([&] { return cache.cached("test-new", path); }));
    CHECK(!fs::exists(old));
    std::ifstream input(fm::platform::path(path), std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(input), {}) == "new audio");
    cache.fetch_now("test-empty");
    CHECK(until([&] { return cache.failed("test-empty"); }));
    CHECK(!cache.cached("test-empty", path));
    cache.stop();

    // A failed HTTP request says why (#155): the curl error reaches the caller's log line.
    fm::server::Get get;
    get.url = "http://127.0.0.1:1/none";
    get.receive_ms = 1000;
    std::string error;
    const unsigned long status = fm::server::http_get(get, nullptr, fm::platform::path_text(dir / "none.bin"), &error);
    CHECK(status == 0);
    CHECK(error.find("curl") != std::string::npos);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "Supply a fixture directory.\n";
        return 2;
    }
    std::error_code ec;
    fs::remove_all(argv[1], ec);
    if (ec || !fs::create_directories(argv[1])) return 2;
    const fs::path root = fs::absolute(argv[1]);
    youtube_and_pcm(root / "youtube");
    server_cache(root / "cache-test");
    std::cout << (failures ? "provider runtime: FAIL\n" : "provider runtime: PASS\n");
    if (failures) { std::lock_guard<std::mutex> lock(log_mutex); std::cerr << log_text; }
    return failures ? 1 : 0;
}
