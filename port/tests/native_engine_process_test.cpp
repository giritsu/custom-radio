// Exercises PcmProcess with a real local WAV and verifies that stopping a piped page decode also
// stops a long-lived descendant of the fake yt-dlp process. No network access or downloaded media.
#include "../src/platform/base.hpp"
#include "../src/youtube.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <sys/types.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
int failures = 0;
#define CHECK(value) do { if (!(value)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #value); ++failures; } } while (0)

void silent_log(const char*, ...) {}

template <typename Predicate> bool until(Predicate predicate, int timeout_ms = 5000)
{
    const uint64_t deadline = fm::platform::ticks() + timeout_ms;
    while (fm::platform::ticks() < deadline) {
        if (predicate()) return true;
        fm::platform::sleep_ms(10);
    }
    return predicate();
}

void le16(std::string& out, unsigned value)
{
    out.push_back(static_cast<char>(value & 255));
    out.push_back(static_cast<char>(value >> 8));
}
void le32(std::string& out, unsigned value)
{
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(value >> (i * 8)));
}

void write_file(const fs::path& path, const std::string& data, bool executable = false)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
    if (executable) fs::permissions(path, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                               fs::perms::others_read | fs::perms::others_exec);
}

bool alive(pid_t pid)
{
    if (pid <= 0) return false;
    if (kill(pid, 0) != 0) return errno == EPERM;
    // An orphan can briefly remain as a zombie even after its fatal signal. It is no longer running.
    std::ifstream status("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    std::getline(status, line);
    const size_t end_name = line.rfind(')');
    return end_name == std::string::npos || end_name + 2 >= line.size() ||
           (line[end_name + 2] != 'Z' && line[end_name + 2] != 'X');
}

void make_wave(const fs::path& path)
{
    constexpr unsigned frames = 4800; // 100 ms at 48 kHz
    std::string wav = "RIFF";
    le32(wav, 36 + frames * 4);
    wav += "WAVEfmt ";
    le32(wav, 16); le16(wav, 1); le16(wav, 2); le32(wav, 48000); le32(wav, 48000 * 4);
    le16(wav, 4); le16(wav, 16); wav += "data"; le32(wav, frames * 4);
    for (unsigned i = 0; i < frames; ++i) {
        le16(wav, (i * 37) % 60000);
        le16(wav, (i * 53 + 1000) % 60000);
    }
    write_file(path, wav);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) { std::fprintf(stderr, "usage: native_engine_process_test <temp directory>\n"); return 2; }
    const fs::path root = fs::absolute(argv[1]);
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "tools");
    const fs::path wave = root / "input.wav";
    const fs::path child_file = root / "yt-dlp-child.pid";
    make_wave(wave);

    // The child is not killed by a shell trap: only PcmProcess's process-group cleanup can stop it.
    const char* fake_ytdlp = R"SH(#!/bin/sh
sleep 300 >/dev/null 2>&1 &
child=$!
printf '%s\n' "$child" > "$PCM_TEST_CHILD_PID"
cat "$PCM_TEST_WAVE"
exec >/dev/null 2>&1
wait "$child"
)SH";
    write_file(root / "tools" / "yt-dlp", fake_ytdlp, true);
    write_file(root / "tools" / "deno", "#!/bin/sh\nexit 0\n", true);
    const fs::path ffmpeg_log = root / "ffmpeg.log";
    write_file(root / "tools" / "ffmpeg", "#!/bin/sh\nexec /usr/bin/ffmpeg \"$@\" 2>\"$PCM_TEST_FFMPEG_LOG\"\n", true);
    setenv("PCM_TEST_CHILD_PID", child_file.c_str(), 1);
    setenv("PCM_TEST_WAVE", wave.c_str(), 1);
    setenv("PCM_TEST_FFMPEG_LOG", ffmpeg_log.c_str(), 1);

    fm::YtConfig config;
    config.dir = fm::platform::path_text(root);
    config.auto_download = false;
    config.auto_update = false;
    config.cache_mb = 1;
    fm::yt_start(&silent_log, config, {}, [](int, std::vector<fm::YtTrack>) {});
    CHECK(until([] { return fm::yt_tools_ready(); }));

    pid_t child = -1;
    {
        fm::PcmProcess pcm;
        CHECK(pcm.start("https://example.invalid/process-tree", 0, true));
        CHECK(until([&] { return fs::exists(child_file); }));
        if (std::ifstream in(child_file); in) in >> child;
        CHECK(child > 0 && alive(child));
        const bool sound = until([&] { return pcm.ready(); });
        CHECK(sound);
        if (sound) {
            std::vector<int16_t> pcm_frames(100 * 2);
            CHECK(pcm.read(pcm_frames.data(), 100) == 100);
            CHECK(pcm_frames[0] == 0 && pcm_frames[1] == 1000);
        }
        pcm.stop();
        CHECK(until([&] { return !alive(child); }, 3000));
        if (alive(child)) kill(child, SIGKILL);
    }
    fm::yt_stop();
    unsetenv("PCM_TEST_CHILD_PID");
    unsetenv("PCM_TEST_WAVE");
    unsetenv("PCM_TEST_FFMPEG_LOG");
    if (failures) {
        std::ifstream log(ffmpeg_log);
        std::fprintf(stderr, "%s", std::string(std::istreambuf_iterator<char>(log), {}).c_str());
    }
    fs::remove_all(root, ec);
    std::printf(failures ? "native engine process cleanup: %d failure(s)\n" : "native engine process cleanup: passed\n", failures);
    return failures ? 1 : 0;
}
