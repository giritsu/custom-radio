// SPDX-License-Identifier: GPL-3.0-or-later
#include "local.h"
#include "SpatialProcessor.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <numeric>
#include <random>
#include <signal.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace radio {
namespace {
constexpr uint32_t kRate = 48000;
constexpr size_t kRingBytes = kRate * 2 * 2 * 2; // two seconds, stereo S16
constexpr size_t kChunkFrames = 1024;
constexpr uint64_t kNsPerSecond = 1000000000ull;

std::string trim(std::string s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

bool parseBool(const std::string& value, bool& out) {
    const auto v = lower(value);
    if (v == "true" || v == "yes" || v == "on" || v == "1") { out = true; return true; }
    if (v == "false" || v == "no" || v == "off" || v == "0") { out = false; return true; }
    return false;
}

std::filesystem::path resolveFolder(const std::string& value, const std::filesystem::path& dataDir) {
    std::filesystem::path p(value);
    if (!value.empty() && value[0] == '~' && (value.size() == 1 || value[1] == '/')) {
        const char *home = std::getenv("HOME");
        p = (home && *home ? std::filesystem::path(home) : std::filesystem::path(".")) / value.substr(1);
    }
    if (p.is_relative()) p = dataDir / p;
    std::error_code ec;
    auto canonical = std::filesystem::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : canonical;
}

std::string fileUrl(const std::filesystem::path& path) {
    std::string out = "file://";
    for (unsigned char c : path.string()) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out += char(c);
        } else {
            char buffer[4];
            std::snprintf(buffer, sizeof buffer, "%%%02X", unsigned(c));
            out += buffer;
        }
    }
    return out;
}

std::string stem(std::filesystem::path path) {
    return path.stem().string();
}

bool audioExtension(std::string ext) {
    ext = lower(std::move(ext));
    if (!ext.empty() && ext.front() == '.') ext.erase(ext.begin());
    static constexpr std::array<const char*, 12> extensions{
        "mp3", "flac", "wav", "ogg", "oga", "opus", "m4a", "aac", "wma", "mka", "webm", "mp4"};
    return std::any_of(extensions.begin(), extensions.end(), [&](const char *e) { return ext == e; });
}

bool onPath(const char *name) {
    const char *path = std::getenv("PATH");
    if (!path || !*path) return false;
    std::string dirs(path);
    size_t start = 0;
    while (start <= dirs.size()) {
        const auto colon = dirs.find(':', start);
        const auto dir = dirs.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
        if (!dir.empty()) {
            const auto candidate = std::filesystem::path(dir) / name;
            if (access(candidate.c_str(), X_OK) == 0) return true;
        }
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return false;
}

// Runs a helper process (ffprobe/ffmpeg) and returns its bounded stdout. Blocking,
// but only on track changes and only for a local file's metadata/artwork.
std::string capture(const std::vector<std::string>& args, size_t maxBytes = 65536) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.data()));
    argv.push_back(nullptr);
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return {};
    const pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return {}; }
    if (pid == 0) {
        if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(127);
        close(fds[0]);
        close(fds[1]);
        const int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(fds[1]);
    std::string out;
    std::array<char, 4096> buffer{};
    for (;;) {
        const ssize_t n = read(fds[0], buffer.data(), buffer.size());
        if (n > 0) {
            if (out.size() < maxBytes)
                out.append(buffer.data(), std::min<size_t>(size_t(n), maxBytes - out.size()));
        } else if (n == 0) break;
        else if (errno != EINTR) break;
    }
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return out;
}

bool isImage(const std::string& bytes) {
    const auto* b = reinterpret_cast<const unsigned char*>(bytes.data());
    const bool png = bytes.size() >= 24 && !std::memcmp(b, "\x89PNG\r\n\x1a\n", 8);
    const bool jpeg = bytes.size() >= 3 && b[0] == 0xff && b[1] == 0xd8 && b[2] == 0xff;
    const bool webp = bytes.size() >= 12 && !std::memcmp(b, "RIFF", 4) && !std::memcmp(b + 8, "WEBP", 4);
    return png || jpeg || webp;
}

std::string coverKey(const std::filesystem::path& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    const auto mtime = std::filesystem::last_write_time(path, ec).time_since_epoch().count();
    uint64_t hash = 1469598103934665603ull;
    const auto mix = [&](const std::string& text) {
        for (unsigned char c : text) { hash ^= c; hash *= 1099511628211ull; }
        hash ^= 0xff; hash *= 1099511628211ull;
    };
    mix(path.string()); mix(std::to_string(size)); mix(std::to_string(mtime));
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(hash));
    return hex;
}

// Extracts the file's own attached picture (APIC/cover stream) into the mod's
// private cache as JPEG, so each track shows its own cover instead of the logo.
std::filesystem::path embeddedCover(const std::filesystem::path& path, const std::filesystem::path& dataDir) {
    if (dataDir.empty()) return {};
    const auto cacheDir = dataDir / "artwork-cache";
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);
    if (ec) return {};
    const auto cached = cacheDir / ("cover-" + coverKey(path) + ".jpg");
    if (std::filesystem::is_regular_file(cached, ec) && std::filesystem::file_size(cached, ec) > 100) return cached;
    const auto bytes = capture({"ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-i", path.string(),
                                "-map", "0:v:0", "-frames:v", "1",
                                "-vf", "scale=600:600:force_original_aspect_ratio=decrease",
                                "-f", "image2pipe", "-vcodec", "mjpeg", "-q:v", "3", "-"}, 4 * 1024 * 1024);
    if (bytes.size() <= 100 || !isImage(bytes)) return {};
    const auto temp = cacheDir / ("cover-" + coverKey(path) + ".tmp." + std::to_string(getpid()));
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return {};
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) { out.close(); std::filesystem::remove(temp, ec); return {}; }
    }
    std::filesystem::rename(temp, cached, ec);
    if (ec) { std::filesystem::remove(temp, ec); return {}; }
    return cached;
}
}

std::filesystem::path defaultMusicFolder() {
    const char *home = std::getenv("HOME");
    if (home && *home) return std::filesystem::path(home) / "Music";
    return std::filesystem::path("Music");
}

void writeDefaultLocalConfig(const std::filesystem::path& file, const std::filesystem::path& folder) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    std::ofstream out(file, std::ios::trunc);
    if (!out) return;
    out << "# Custom Radio settings (reloaded while the game is running)\n"
        << "# source: local = play music files from music_dir; spotify = play Spotify desktop\n"
        << "source = local\n"
        << "# Folder scanned recursively for .mp3 .flac .wav .ogg .opus .m4a .aac .wma .mka .webm .mp4\n"
        << "music_dir = " << folder.string() << "\n"
        << "# Random track order (Ctrl+Shift+R in the car also toggles it)\n"
        << "shuffle = true\n"
        << "# At the end of the playlist: all, one, off\n"
        << "repeat = all\n";
}

bool readLocalConfig(const std::filesystem::path& file, const std::filesystem::path& dataDir, LocalSettings& out) {
    std::ifstream in(file);
    if (!in) return false;
    LocalSettings parsed;
    parsed.folder = defaultMusicFolder();
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (first && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xef &&
            static_cast<unsigned char>(line[1]) == 0xbb && static_cast<unsigned char>(line[2]) == 0xbf)
            line.erase(0, 3);
        first = false;
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const auto key = lower(trim(line.substr(0, eq)));
        auto value = trim(line.substr(eq + 1));
        if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                                  (value.front() == '\'' && value.back() == '\'')))
            value = value.substr(1, value.size() - 2);
        if (key == "source") {
            const auto v = lower(value);
            if (v == "spotify") parsed.local = false;
            else if (v == "local") parsed.local = true;
        } else if (key == "music_dir" || key == "folder" || key == "music_folder" || key == "music") {
            if (!value.empty()) parsed.folder = resolveFolder(value, dataDir);
        } else if (key == "shuffle") {
            bool flag = parsed.shuffle;
            if (parseBool(value, flag)) parsed.shuffle = flag;
        } else if (key == "repeat") {
            const auto v = lower(value);
            if (v == "all") parsed.repeat = LocalSettings::Repeat::All;
            else if (v == "one") parsed.repeat = LocalSettings::Repeat::One;
            else if (v == "off" || v == "none") parsed.repeat = LocalSettings::Repeat::Off;
        }
    }
    out = parsed;
    return true;
}

struct LocalAudio::Impl {
    AudioConfig config;
    sr_output output;
    const std::atomic<bool> *emergencyMute{}, *hostPaused{};
    LocalSettings settings;
    bool haveFfmpeg{}, haveFfprobe{};
    std::mt19937 rng;

    std::vector<std::filesystem::path> files;
    std::vector<size_t> order;
    size_t pos{}, current{};
    bool scanned{}, hasTrack{}, userPaused{}, ended{};

    int fd{-1};
    pid_t child{-1};
    bool eof{true};
    std::vector<uint8_t> ring;
    size_t ringHead{}, ringSize{};
    uint64_t captured{}, rendered{}, underruns{}, overruns{};

    MixState currentMix;
    spotify_radio::SpatialProcessor dsp;
    Track track;
    std::string status{"Local: waiting for game state"};

    bool timing{}, activeWas{};
    uint64_t lastNs{}, fracNs{};
    std::vector<int16_t> pcmInput, pcmOutput;
    std::vector<float> floatSamples;

    Impl(const AudioConfig& c, sr_output o, const std::atomic<bool> *mute, const std::atomic<bool> *paused)
        : config(c), output(o), emergencyMute(mute), hostPaused(paused),
          rng(std::random_device{}() ^ uint32_t(std::chrono::steady_clock::now().time_since_epoch().count())),
          ring(kRingBytes), dsp(c.spatial, float(kRate)),
          pcmInput(kChunkFrames * 2), pcmOutput(kChunkFrames * 2), floatSamples(kChunkFrames * 2) {
        haveFfmpeg = onPath("ffmpeg");
        haveFfprobe = onPath("ffprobe");
    }
    ~Impl() {
        stopDecoder();
        output.flush(output.context);
    }

    void stopDecoder() {
        if (fd >= 0) { close(fd); fd = -1; }
        if (child > 0) {
            kill(child, SIGTERM);
            int status = 0;
            while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
            child = -1;
        }
        eof = true;
    }

    void scan() {
        scanned = true;
        files.clear();
        std::error_code ec;
        if (!std::filesystem::is_directory(settings.folder, ec)) {
            order.clear();
            hasTrack = false;
            status = "Local: music folder not found: " + settings.folder.string();
            return;
        }
        for (std::filesystem::recursive_directory_iterator it(
                 settings.folder, std::filesystem::directory_options::skip_permission_denied, ec),
             end;
             !ec && it != end; it.increment(ec)) {
            std::error_code fileError;
            if (!it->is_regular_file(fileError)) continue;
            const auto name = it->path().filename().string();
            if (name.empty() || name[0] == '.') continue;
            if (!audioExtension(it->path().extension().string())) continue;
            files.push_back(it->path());
            if (files.size() >= 10000) break;
        }
        std::sort(files.begin(), files.end());
        if (files.empty()) {
            order.clear();
            hasTrack = false;
            status = "Local: no music files in " + settings.folder.string();
            return;
        }
    }

    size_t orderIndex(size_t file) const {
        const auto it = std::find(order.begin(), order.end(), file);
        return it == order.end() ? 0 : size_t(it - order.begin());
    }

    void rebuildOrder() {
        order.resize(files.size());
        std::iota(order.begin(), order.end(), size_t{0});
        if (settings.shuffle && files.size() > 1) {
            std::shuffle(order.begin(), order.end(), rng);
            if (hasTrack) {
                const auto it = std::find(order.begin(), order.end(), current);
                if (it != order.end() && it != order.begin()) std::rotate(order.begin(), it, it + 1);
            }
        }
        pos = hasTrack ? orderIndex(current) : 0;
    }

    void readMetadata(const std::filesystem::path& path) {
        track = Track{};
        track.title = stem(path);
        track.id = path.string();
        track.artwork.clear();
        std::string titleTag, artistTag;
        if (haveFfprobe) {
            // Format tags only: stream tags belong to the attached picture stream
            // ("cover"/"Album cover") and must never replace the track title.
            const auto text = capture({"ffprobe", "-v", "error", "-show_entries",
                                       "format_tags=title,artist,album",
                                       "-of", "default=noprint_wrappers=1", path.string()});
            std::istringstream lines(text);
            std::string line;
            while (std::getline(lines, line)) {
                line = trim(line);
                const auto prefix = lower(line.substr(0, std::min<size_t>(4, line.size())));
                if (prefix != "tag:") continue;
                const auto eq = line.find('=', 4);
                if (eq == std::string::npos) continue;
                const auto key = lower(trim(line.substr(4, eq - 4)));
                const auto value = trim(line.substr(eq + 1));
                if (value.empty()) continue;
                if (key == "title" && titleTag.empty()) titleTag = value;
                else if (key == "artist" && artistTag.empty()) artistTag = value;
            }
        }
        if (!titleTag.empty()) track.title = titleTag;
        track.artist = artistTag;
        if (const auto embedded = embeddedCover(path, config.dataDir); !embedded.empty()) {
            track.artwork = fileUrl(embedded);
            return;
        }
        static constexpr std::array<const char*, 10> covers{
            "cover.jpg", "cover.jpeg", "cover.png", "folder.jpg", "folder.png",
            "front.jpg", "front.png", "album.jpg", "album.png", "artwork.jpg"};
        const std::filesystem::path parents[2] = {path.parent_path(), settings.folder};
        for (const auto& dir : parents) {
            std::error_code ec;
            for (const char *name : covers) {
                const auto candidate = dir / name;
                if (std::filesystem::is_regular_file(candidate, ec)) {
                    track.artwork = fileUrl(candidate);
                    return;
                }
            }
        }
    }

    bool spawnDecoder(const std::filesystem::path& path) {
        if (!haveFfmpeg) return false;
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) != 0) return false;
        const pid_t pid = fork();
        if (pid < 0) { close(fds[0]); close(fds[1]); return false; }
        if (pid == 0) {
            if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(127);
            close(fds[0]);
            close(fds[1]);
            const int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
            std::vector<std::string> args{"ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
                                          "-i", path.string(), "-map", "0:a:0", "-vn", "-f", "s16le",
                                          "-acodec", "pcm_s16le", "-ar", "48000", "-ac", "2", "-"};
            std::vector<char*> argv;
            argv.reserve(args.size() + 1);
            for (auto& a : args) argv.push_back(a.data());
            argv.push_back(nullptr);
            execvp(argv[0], argv.data());
            _exit(127);
        }
        close(fds[1]);
        fd = fds[0];
        const int flags = fcntl(fd, F_GETFL, 0);
        if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
            close(fd);
            fd = -1;
            kill(pid, SIGTERM);
            int st = 0;
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            return false;
        }
        child = pid;
        eof = false;
        ringHead = ringSize = 0;
        return true;
    }

    void startTrack(size_t orderPosition, bool manual) {
        (void)manual;
        stopDecoder();
        userPaused = false;
        ended = false;
        hasTrack = false;
        timing = false;
        fracNs = 0;
        if (order.empty()) {
            status = files.empty() ? "Local: no music files" : status;
            return;
        }
        pos = std::min(orderPosition, order.size() - 1);
        current = order[pos];
        const auto& path = files[current];
        readMetadata(path);
        hasTrack = true;
        if (!spawnDecoder(path)) {
            status = haveFfmpeg ? "Local: cannot start ffmpeg for " + path.filename().string()
                                : "Local: ffmpeg not found (install ffmpeg)";
            ended = true;
            track.status = "Paused";
            return;
        }
        track.status = "Playing";
        status = track.artist.empty() ? "Local: " + track.title : "Local: " + track.title + " - " + track.artist;
    }

    void refill() {
        if (fd < 0 || eof) return;
        while (ringSize + 4096 <= ring.size()) {
            const size_t writeAt = (ringHead + ringSize) % ring.size();
            const size_t contiguous = ring.size() - writeAt;
            const size_t freeBytes = ring.size() - ringSize;
            const size_t want = std::min({contiguous, freeBytes, size_t(16384)});
            if (want < 4) break;
            const ssize_t n = read(fd, ring.data() + writeAt, want);
            if (n > 0) {
                ringSize += size_t(n);
                captured += size_t(n) / 4;
                continue;
            }
            if (n == 0) { eof = true; break; }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            eof = true;
            break;
        }
    }

    void consume(int16_t *out, size_t frames) {
        size_t framesLeft = frames;
        size_t outIndex = 0;
        while (framesLeft > 0 && ringSize >= 4) {
            const size_t takeFrames = std::min<size_t>(framesLeft, ringSize / 4);
            const size_t takeBytes = takeFrames * 4;
            const size_t contiguous = std::min(takeBytes, ring.size() - ringHead);
            std::memcpy(reinterpret_cast<uint8_t*>(out + outIndex * 2), ring.data() + ringHead, contiguous);
            if (contiguous < takeBytes)
                std::memcpy(reinterpret_cast<uint8_t*>(out + outIndex * 2) + contiguous, ring.data(), takeBytes - contiguous);
            ringHead = (ringHead + takeBytes) % ring.size();
            ringSize -= takeBytes;
            outIndex += takeFrames;
            framesLeft -= takeFrames;
        }
        if (framesLeft > 0) {
            std::memset(out + outIndex * 2, 0, framesLeft * 4);
            underruns += framesLeft;
        }
    }

    void advance(bool manual) {
        if (files.empty()) return;
        if (!manual && settings.repeat == LocalSettings::Repeat::One) {
            startTrack(pos, manual);
            return;
        }
        if (pos + 1 < order.size()) {
            startTrack(pos + 1, manual);
            return;
        }
        if (manual || settings.repeat == LocalSettings::Repeat::All) {
            if (settings.shuffle && files.size() > 1) {
                std::shuffle(order.begin(), order.end(), rng);
                if (!order.empty() && order[0] == current) std::rotate(order.begin(), order.begin() + 1, order.end());
            }
            startTrack(0, manual);
            return;
        }
        stopDecoder();
        ended = true;
        track.status = "Paused";
        status = "Local: end of playlist";
    }

    void command(uint32_t cmd) {
        if (cmd == SR_SHUFFLE) {
            settings.shuffle = !settings.shuffle;
            if (!files.empty()) rebuildOrder();
            status = std::string("Local: shuffle ") + (settings.shuffle ? "on" : "off");
            return;
        }
        if (files.empty()) return;
        if (cmd == SR_TOGGLE) {
            if (ended) {
                ended = false;
                userPaused = false;
                if (settings.shuffle && files.size() > 1) rebuildOrder();
                startTrack(0, false);
            } else {
                userPaused = !userPaused;
                if (userPaused) {
                    output.flush(output.context);
                    dsp = spotify_radio::SpatialProcessor(config.spatial, float(kRate));
                    timing = false;
                    activeWas = false;
                    track.status = "Paused";
                    status = "Local: paused";
                } else {
                    lastNs = 0;
                }
            }
            return;
        }
        if (cmd == SR_NEXT) {
            if (ended) {
                ended = false;
                if (settings.shuffle && files.size() > 1) rebuildOrder();
                startTrack(0, true);
            } else if (pos + 1 < order.size()) {
                startTrack(pos + 1, true);
            } else {
                if (settings.shuffle && files.size() > 1) {
                    std::shuffle(order.begin(), order.end(), rng);
                    if (!order.empty() && order[0] == current) std::rotate(order.begin(), order.begin() + 1, order.end());
                }
                startTrack(0, true);
            }
            return;
        }
        if (cmd == SR_PREVIOUS) {
            ended = false;
            startTrack(pos > 0 ? pos - 1 : 0, true);
        }
    }

    LocalResult result() {
        LocalResult out;
        out.track = track;
        out.status = status;
        out.stats.captured = captured;
        out.stats.rendered = rendered;
        out.stats.underruns = underruns;
        out.stats.overruns = overruns;
        out.stats.routed = hasTrack ? 1u : 0u;
        out.stats.status = status;
        return out;
    }

    LocalResult service(bool selected, uint64_t now) {
        if (!scanned) scan();
        if (files.empty()) {
            if (activeWas) { output.flush(output.context); activeWas = false; }
            track.status = "Paused";
            if (status.empty()) status = "Local: no music files";
            return result();
        }
        const bool muted = currentMix.hardMute ||
            (emergencyMute && emergencyMute->load(std::memory_order_relaxed)) ||
            (hostPaused && hostPaused->load(std::memory_order_relaxed)) ||
            now < currentMix.time || now - currentMix.time > currentMix.lifetime;
        const bool active = !muted && selected && !userPaused && !ended;
        if (!active) {
            if (activeWas) {
                output.flush(output.context);
                dsp = spotify_radio::SpatialProcessor(config.spatial, float(kRate));
                activeWas = false;
                timing = false;
            }
            if (!ended && !userPaused && hasTrack) {
                track.status = "Paused";
                status = "Local: paused";
            } else if (ended) {
                track.status = "Paused";
            }
            return result();
        }
        if (!hasTrack) {
            startTrack(0, false);
            if (!hasTrack) return result();
        }
        if (!activeWas) {
            activeWas = true;
            dsp = spotify_radio::SpatialProcessor(config.spatial, float(kRate));
        }
        if (!timing || lastNs == 0) {
            timing = true;
            lastNs = now;
            fracNs = 0;
        }
        uint64_t elapsed = now > lastNs ? now - lastNs : 0;
        lastNs = now;
        if (elapsed > 250000000ull) elapsed = 250000000ull;
        uint64_t numerator = elapsed * kRate + fracNs;
        uint64_t frames = numerator / kNsPerSecond;
        fracNs = numerator % kNsPerSecond;
        track.status = "Playing";
        status = track.artist.empty() ? "Local: " + track.title : "Local: " + track.title + " - " + track.artist;
        while (frames > 0) {
            refill();
            const size_t chunk = size_t(std::min<uint64_t>(frames, kChunkFrames));
            consume(pcmInput.data(), chunk);
            dsp.setRadioVolume(currentMix.volume);
            const bool audible = dsp.render(pcmInput.data(), pcmOutput.data(), unsigned(chunk),
                                            currentMix.gain, currentMix.mode);
            if (!audible) std::fill_n(pcmOutput.data(), chunk * 2, int16_t{0});
            for (size_t i = 0; i < chunk * 2; ++i) floatSamples[i] = pcmOutput[i] / 32768.f;
            const size_t written = std::min<size_t>(chunk * 2, output.write(output.context, floatSamples.data(), chunk * 2));
            rendered += written / 2;
            overruns += chunk - written / 2;
            frames -= chunk;
            if (ringSize < 4 && eof) {
                advance(false);
                break;
            }
        }
        if (ringSize < 4 && eof && !ended) advance(false);
        if (ended) {
            activeWas = false;
            output.flush(output.context);
        }
        return result();
    }
};

LocalAudio::LocalAudio(const AudioConfig& config, sr_output output, const std::atomic<bool> *mute,
                       const std::atomic<bool> *paused)
    : impl_(std::make_unique<Impl>(config, output, mute, paused)) {}

LocalAudio::~LocalAudio() = default;

void LocalAudio::configure(const LocalSettings& settings) {
    const bool folderChanged = impl_->settings.folder != settings.folder;
    const bool shuffleChanged = impl_->settings.shuffle != settings.shuffle;
    impl_->settings = settings;
    if (folderChanged || !impl_->scanned) {
        impl_->stopDecoder();
        impl_->hasTrack = false;
        impl_->ended = false;
        impl_->userPaused = false;
        impl_->timing = false;
        impl_->scan();
        impl_->rebuildOrder();
        impl_->status = impl_->files.empty() ? impl_->status : "Local: ready";
        return;
    }
    if (shuffleChanged && !impl_->files.empty()) impl_->rebuildOrder();
}

void LocalAudio::update(MixState state) { impl_->currentMix = state; }

void LocalAudio::command(uint32_t command) { impl_->command(command); }

LocalResult LocalAudio::service(bool selected, uint64_t now) { return impl_->service(selected, now); }
}
