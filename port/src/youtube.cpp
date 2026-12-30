// youtube.cpp -- YouTube / YouTube Music playlists and their native Linux tools.
#include "youtube.hpp"
#include "json_lite.hpp"
#include "server_music.hpp"
#include "platform/base.hpp"
#include "platform/programs.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
namespace fs = std::filesystem;

namespace fm {
namespace {

using json::Json;
using json::JsonParser;
using Args = std::vector<std::string>;

LogFn g_log = nullptr;
YtConfig g_cfg;
std::wstring g_tools, g_cache;
std::mutex g_ffmpeg_mu;
std::string g_ffmpeg;
std::atomic<bool> g_ready{false};

std::string get_ffmpeg_path()
{
    std::lock_guard<std::mutex> lock(g_ffmpeg_mu);
    return g_ffmpeg;
}

void set_ffmpeg_path(std::string path)
{
    std::lock_guard<std::mutex> lock(g_ffmpeg_mu);
    g_ffmpeg = std::move(path);
}
std::atomic<bool> g_quit{false};
std::thread g_setup, g_cacher;
std::mutex g_mu;
std::condition_variable g_cv;
int g_cache_mb = 2048;
bool g_prune = false, g_deferred_prune = false;
std::map<std::string, int> g_pinned;
std::deque<std::string> g_queue;
std::string g_downloading;
struct Preload {
    int mode = 0, songs = 50, mb = 500;
    std::string source;
    std::vector<std::string> ids;
    size_t pos = 0;
    int count = 0;
    unsigned long long bytes = 0;
    bool done = true;
    unsigned gen = 0;
    std::set<std::string> failed;
} g_pre;
struct AddJob {
    std::string url;
    std::function<void(std::vector<YtTrack>, std::string)> done;
    bool retry_tools = false;
};
std::mutex g_add_mu;
std::condition_variable g_add_cv;
std::deque<AddJob> g_add;
std::atomic<bool> g_started{false};

#define L(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

fs::path tool_path(const char* name) { return platform::path(g_tools) / name; }

bool executable(const fs::path& path)
{
    std::error_code ec;
    return fs::is_regular_file(path, ec) && !ec && ::access(path.c_str(), X_OK) == 0;
}

std::string on_path(const char* name)
{
    const char* path = std::getenv("PATH");
    if (!path) return {};
    const std::string all(path);
    for (size_t at = 0;;) {
        const size_t colon = all.find(':', at);
        const std::string part = all.substr(at, colon == std::string::npos ? colon : colon - at);
        const fs::path candidate = fs::path(part.empty() ? "." : part) / name;
        if (executable(candidate)) return candidate.string();
        if (colon == std::string::npos) break;
        at = colon + 1;
    }
    return {};
}

// ---- argv processes (no command interpreter, so titles and URLs are never shell syntax) --------------
pid_t spawn_process(const Args& args, int input = -1, int output = -1, int error = -1, bool background = false)
{
    if (args.empty() || args.front().empty()) return -1;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attrs;
    if (posix_spawn_file_actions_init(&actions) != 0) return -1;
    if (posix_spawnattr_init(&attrs) != 0) {
        posix_spawn_file_actions_destroy(&actions);
        return -1;
    }
    auto redirection = [&](int fd, int source, int flags) {
        return source >= 0 ? posix_spawn_file_actions_adddup2(&actions, source, fd)
                           : posix_spawn_file_actions_addopen(&actions, fd, "/dev/null", flags, 0);
    };
    bool ok = redirection(STDIN_FILENO, input, O_RDONLY) == 0 &&
              redirection(STDOUT_FILENO, output, O_WRONLY) == 0 &&
              redirection(STDERR_FILENO, error, O_WRONLY) == 0;
    if (ok) ok = posix_spawnattr_setflags(&attrs, POSIX_SPAWN_SETPGROUP) == 0 &&
                 posix_spawnattr_setpgroup(&attrs, 0) == 0;
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    pid_t pid = -1;
    if (ok && posix_spawnp(&pid, args.front().c_str(), &actions, &attrs, argv.data(), environ) != 0) pid = -1;
    if (pid > 0) setpriority(PRIO_PROCESS, static_cast<id_t>(pid), background ? 19 : 5);
    posix_spawnattr_destroy(&attrs);
    posix_spawn_file_actions_destroy(&actions);
    return pid;
}

bool reap(pid_t& pid, int* status = nullptr)
{
    if (pid <= 0) return true;
    int local = 0;
    const pid_t got = waitpid(pid, &local, WNOHANG);
    if (got == pid) {
        pid = -1;
        if (status) *status = local;
        return true;
    }
    return false;
}

void terminate(pid_t& pid, pid_t group = -1, int* exit_status = nullptr)
{
    const pid_t pg = group > 0 ? group : pid;
    if (pg > 0) kill(-pg, SIGTERM);
    if (pid <= 0) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < deadline) {
        if (reap(pid, exit_status)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (pg > 0) kill(-pg, SIGKILL);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (exit_status) *exit_status = status;
    pid = -1;
}

bool spawn_capture(const Args& args, pid_t& pid, int& output)
{
    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC) != 0) return false;
    pid = spawn_process(args, -1, pipes[1], -1);
    close(pipes[1]);
    if (pid <= 0) { close(pipes[0]); return false; }
    output = pipes[0];
    const int flags = fcntl(output, F_GETFL, 0);
    if (flags >= 0) fcntl(output, F_SETFL, flags | O_NONBLOCK);
    return true;
}

bool run_host(const Args& args, std::string& out, unsigned timeout_ms, int* code, std::string* err_out = nullptr)
{
    out.clear();
    if (err_out) err_out->clear();
    platform::StartedProgram process;
    const int error = platform::start_host_program(args, -1, 0, true, process);
    if (error != 0) {
        if (err_out) *err_out = "host helper error " + std::to_string(error);
        if (code) *code = 1;
        return false;
    }
    for (int fd : {process.output, process.errors}) {
        const int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    const auto started = std::chrono::steady_clock::now();
    bool out_open = process.output >= 0, err_open = process.errors >= 0;
    bool cancelled = false;
    char buffer[65536];
    while (out_open || err_open) {
        pollfd fds[2] = {{out_open ? process.output : -1, POLLIN | POLLHUP, 0},
                         {err_open ? process.errors : -1, POLLIN | POLLHUP, 0}};
        const int ready = poll(fds, 2, 50);
        if (ready < 0 && errno != EINTR) break;
        if (ready > 0) {
            for (int which = 0; which < 2; ++which) {
                bool& open = which == 0 ? out_open : err_open;
                if (!open || fds[which].fd < 0) continue;
                for (;;) {
                    const ssize_t got = read(fds[which].fd, buffer, sizeof buffer);
                    if (got > 0) {
                        if (which == 0) out.append(buffer, static_cast<size_t>(got));
                        else if (err_out && err_out->size() < 4096) {
                            const size_t room = 4096 - err_out->size();
                            err_out->append(buffer, std::min(room, static_cast<size_t>(got)));
                        }
                        continue;
                    }
                    if (got == 0) open = false;
                    else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) open = false;
                    break;
                }
            }
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        if (elapsed > timeout_ms || g_quit.load(std::memory_order_acquire)) {
            cancelled = true;
            break;
        }
    }
    // Closing the helper pipes ends the hosted process; never signal its bare PID
    // because PengVIn's helper reaps it and the PID may already be recycled.
    const bool finished = !cancelled && !out_open && !err_open;
    platform::close_started(process);
    if (cancelled && err_out && err_out->empty()) *err_out = "timed out";
    if (code) *code = finished ? 0 : 1;
    return finished;
}

bool run(const Args& args, std::string& out, unsigned timeout_ms, int* code = nullptr, std::string* err_out = nullptr)
{
    out.clear();
    if (err_out) err_out->clear();
    if (platform::host_programs_available() && !args.empty() &&
        args.front() == tool_path("yt-dlp").string())
        return run_host(args, out, timeout_ms, code, err_out);
    pid_t pid;
    int fd;
    if (!spawn_capture(args, pid, fd)) return false;
    const auto started = std::chrono::steady_clock::now();
    bool exited = false, eof = false, cancelled = false;
    int status = 0;
    char buffer[65536];
    while (!cancelled) {
        for (;;) {
            const ssize_t got = ::read(fd, buffer, sizeof buffer);
            if (got > 0) { out.append(buffer, static_cast<size_t>(got)); continue; }
            if (!got) eof = true;
            if (got < 0 && errno == EINTR) continue;
            break;
        }
        exited = reap(pid, &status);
        if (eof || exited) break;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        if (elapsed > timeout_ms || g_quit.load(std::memory_order_acquire)) cancelled = true;
        pollfd pfd{fd, POLLIN | POLLHUP, 0};
        const int ready = poll(&pfd, 1, 20);
        if (ready < 0 && errno != EINTR) break;
    }
    if (cancelled) terminate(pid, -1, &status);
    else if (!exited) reap(pid, &status);
    close(fd);
    if (pid > 0) terminate(pid, -1, &status);
    if (code) *code = WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1;
    return true;
}

std::string youtube_lang()
{
    static const std::string lang = [] {
        const char* locale = std::getenv("LC_ALL");
        if (!locale || !*locale) locale = std::getenv("LC_MESSAGES");
        if (!locale || !*locale) locale = std::getenv("LANG");
        return locale ? youtube_lang_code(locale) : std::string();
    }();
    return lang;
}

Args ytdlp_args(const Args& extra = {})
{
    Args args{tool_path("yt-dlp").string(), "--no-config", "--no-warnings", "--js-runtimes",
              "deno:" + tool_path("deno").string(), "--ffmpeg-location", get_ffmpeg_path()};
    const std::string lang = youtube_lang();
    if (!lang.empty()) {
        args.push_back("--extractor-args");
        args.push_back("youtube:lang=" + lang);
    }
    args.insert(args.end(), extra.begin(), extra.end());
    return args;
}

// ---- downloads and canonical Linux tools -----------------------------------------------------------
// Downloads url to file: through the environment's proxy settings first, then straight if that failed at
// the connection level (#155: a download that failed at once, with nothing in the log). Every failed way
// says why (HTTP status, curl error text).
bool download(const std::wstring& url, const std::wstring& file)
{
    const fs::path target = platform::path(file), temporary = platform::path(file + L".download");
    const char* const proxy_vars[] = {"http_proxy", "https_proxy", "all_proxy", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY"};
    bool proxy_set = false;
    for (const char* name : proxy_vars)
        if (const char* value = std::getenv(name); value && *value) proxy_set = true;
    for (int pass = 0; pass < (proxy_set ? 2 : 1); ++pass) {
        server::Get get;
        get.url = platform::narrow(url);
        get.agent = L"GTA6CustomRadio/2.1.1";
        get.receive_ms = 60000;
        get.follow_redirects = true;
        get.quit = &g_quit;
        get.no_proxy = pass > 0;
        std::string why;
        const unsigned long status = server::http_get(get, nullptr, platform::path_text(temporary), &why);
        if (status == 200) {
            std::error_code ec;
            fs::rename(temporary, target, ec);
            if (ec) {
                L("youtube: download failed: couldn't save the file (%s)", ec.message().c_str());
                std::error_code ignored;
                fs::remove(temporary, ignored);
                return false;
            }
            return true;
        }
        std::error_code ec;
        fs::remove(temporary, ec);
        if (status != 0) {
            L("youtube: download failed (HTTP %lu)", status);
            return false;   // the internet answered: another way won't help
        }
        if (why.empty()) why = "no answer";
        if (pass == 0 && proxy_set) {
            L("youtube: download failed with the proxy settings (%s); trying again without a proxy", why.c_str());
            continue;
        }
        L("youtube: download failed: %s", why.c_str());
        return false;
    }
    return false;
}

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool find_file(const fs::path& dir, const std::wstring& name, fs::path& found, int depth = 0)
{
    if (depth > 4) return false;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) { ec.clear(); continue; }
        if (fs::is_directory(status) && !fs::is_symlink(status)) {
            if (find_file(it->path(), name, found, depth + 1)) return true;
        } else if (fs::is_regular_file(status) && lower(it->path().filename().string()) == lower(platform::narrow(name))) {
            found = it->path();
            return true;
        }
    }
    return false;
}

bool fetch_from_zip(const std::wstring& url, const std::wstring& name, const char* what)
{
    const fs::path zip = platform::path(g_tools) / (platform::narrow(name) + ".zip");
    const fs::path tmp = platform::path(g_tools) / ("unpack-" + platform::narrow(name));
    L("youtube: downloading %s ...", what);
    if (!download(url, platform::path_text(zip))) { L("youtube: could not download %s", what); return false; }
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    const std::string unzip = on_path("unzip");
    const std::string bsdtar = unzip.empty() ? on_path("bsdtar") : std::string();
    const std::string python3 = (unzip.empty() && bsdtar.empty()) ? on_path("python3") : std::string();
    std::string out;
    int code = 1;
    bool unpacked = false;
    if (!unzip.empty()) {
        unpacked = run({unzip, "-q", "-o", zip.string(), "-d", tmp.string()}, out, 600000, &code) && code == 0;
    } else if (!bsdtar.empty()) {
        unpacked = run({bsdtar, "-xf", zip.string(), "-C", tmp.string()}, out, 600000, &code) && code == 0;
    } else if (!python3.empty()) {
        unpacked = run({python3, "-m", "zipfile", "-e", zip.string(), tmp.string()}, out, 600000, &code) && code == 0;
    }
    fs::path found;
    const fs::path destination = platform::path(g_tools) / platform::narrow(name);
    bool ok = unpacked && find_file(tmp, name, found);
    if (ok) fs::rename(found, destination, ec);
    if (ok && !ec) fs::permissions(destination, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                                fs::perms::others_read | fs::perms::others_exec,
                                  fs::perm_options::replace, ec);
    ok = ok && !ec && executable(destination);
    fs::remove_all(tmp, ec);
    fs::remove(zip, ec);
    L(ok ? "youtube: %s ready" : "youtube: could not unpack %s", what);
    return ok;
}

bool ensure_tools()
{
    std::error_code ec;
    fs::create_directories(platform::path(g_tools), ec);
    if (ec) return false;
    const fs::path ytdlp = tool_path("yt-dlp"), deno = tool_path("deno");
    const bool had_ytdlp = executable(ytdlp);
    const fs::path local_ffmpeg = tool_path("ffmpeg");
    const std::string resolved_ffmpeg = executable(local_ffmpeg) ? local_ffmpeg.string() : on_path("ffmpeg");
    set_ffmpeg_path(resolved_ffmpeg);
    bool ok = true;
    if (!had_ytdlp || !executable(deno) || resolved_ffmpeg.empty()) {
        if (!g_cfg.auto_download) {
            L("youtube: yt-dlp, deno and ffmpeg are needed in %s (auto download is off; ffmpeg may also be on PATH)",
              platform::narrow(g_tools).c_str());
            return false;
        }
        L("youtube: first use: downloading the yt-dlp and deno tools YouTube needs");
    }
    if (!had_ytdlp) {
        L("youtube: downloading yt-dlp ...");
        ok = download(L"https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp_linux", platform::path_text(ytdlp));
        if (ok) fs::permissions(ytdlp, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                      fs::perms::others_read | fs::perms::others_exec, fs::perm_options::replace, ec);
        ok = ok && !ec && executable(ytdlp);
        L(ok ? "youtube: yt-dlp ready" : "youtube: could not download yt-dlp");
    }
    if (ok && !executable(deno)) {
        ok = fetch_from_zip(L"https://github.com/denoland/deno/releases/latest/download/deno-x86_64-unknown-linux-gnu.zip",
                            L"deno", "deno");
    }
    if (ok && get_ffmpeg_path().empty()) {
        L("youtube: ffmpeg is required; install ffmpeg or place it in %s",
          platform::narrow(g_tools).c_str());
        ok = false;
    }
    if (ok && had_ytdlp && g_cfg.auto_update) {
        // Check for yt-dlp updates at most once per 24 hours with a bounded timeout
        // so normal startups never stall reading playlists.
        std::error_code ec;
        const auto mtime = fs::last_write_time(ytdlp, ec);
        const bool stale = ec || (fs::file_time_type::clock::now() - mtime) > std::chrono::hours(24);
        if (stale) {
            std::string out;
            run({ytdlp.string(), "-U"}, out, 30000);
            if (out.find("Updated yt-dlp") != std::string::npos) L("youtube: yt-dlp updated");
            fs::last_write_time(ytdlp, fs::file_time_type::clock::now(), ec);
        }
    }
    return ok;
}

std::string query_param(const std::string& url, const std::string& key)
{
    const size_t q = url.find('?');
    if (q == std::string::npos) return {};
    const size_t frag = url.find('#', q);
    const std::string tail = url.substr(q + 1, frag == std::string::npos ? std::string::npos : frag - q - 1);
    const std::string prefix = key + "=";
    for (size_t i = 0; i < tail.size();) {
        const size_t amp = tail.find('&', i);
        const std::string part = tail.substr(i, amp == std::string::npos ? std::string::npos : amp - i);
        if (part.rfind(prefix, 0) == 0) return part.substr(prefix.size());
        if (amp == std::string::npos) break;
        i = amp + 1;
    }
    return {};
}

std::string trim_last_line(const std::string& text)
{
    size_t end = text.size();
    while (end > 0 && (text[end - 1] == '\n' || text[end - 1] == '\r' || text[end - 1] == ' ')) --end;
    if (end == 0) return {};
    const size_t start = text.rfind('\n', end - 1);
    std::string line = text.substr(start == std::string::npos ? 0 : start + 1,
                                   start == std::string::npos ? end : end - start - 1);
    if (line.size() > 180) line.resize(180);
    return line;
}

bool all_digits(const std::string& s) { return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos; }

bool soundcloud_entry(const Json& j)
{
    const std::string key = j.s("ie_key").empty() ? j.s("extractor_key") : j.s("ie_key");
    return key.rfind("Soundcloud", 0) == 0 || j.s("url").find("soundcloud.com") != std::string::npos ||
           j.s("webpage_url").find("soundcloud.com") != std::string::npos;
}

std::string soundcloud_id(const Json& j)
{
    std::string n = j.s("id");
    if (!all_digits(n)) {
        const std::string u = j.s("url");
        const size_t at = u.find("/tracks/");
        n = at == std::string::npos ? std::string() : u.substr(at + 8, u.find_first_not_of("0123456789", at + 8) - (at + 8));
    }
    return all_digits(n) ? "sc-" + n : std::string();
}

YtTrack track_from(const Json& j)
{
    YtTrack t;
    t.id = soundcloud_entry(j) ? soundcloud_id(j) : j.s("id");
    t.title = j.s("title");
    t.duration = j.n("duration");
    std::string artist = j.s("artist");
    if (artist.empty()) artist = j.s("channel");
    if (artist.empty()) artist = j.s("uploader");
    const std::string topic = " - Topic";
    if (artist.size() > topic.size() && artist.compare(artist.size() - topic.size(), topic.size(), topic) == 0)
        artist.resize(artist.size() - topic.size());
    t.artist = artist;
    const size_t sep = t.title.find(" - ");
    if (sep != std::string::npos && j.s("artist").empty() && j.s("channel").find(" - Topic") == std::string::npos) {
        t.artist = t.title.substr(0, sep);
        t.title = t.title.substr(sep + 3);
    }
    for (auto* text : {&t.title, &t.artist}) std::replace(text->begin(), text->end(), '~', '-');
    return t;
}

std::vector<YtTrack> list(const std::string& url, std::string* name = nullptr, bool full = false)
{
    std::vector<YtTrack> out;
    std::string text, err;
    int code = 1;
    const std::string list_id = query_param(url, "list");
    const bool is_playlist = !list_id.empty() || url.find("/playlist") != std::string::npos ||
                             url.find("/sets/") != std::string::npos;
    // YouTube Mixes (list=RD...) are infinite paginated feeds: without --playlist-end
    // yt-dlp loops until the process timeout and produces 0 bytes. Cap only endless
    // Mixes to 100 tracks; regular playlists and SoundCloud sets stay uncapped.
    const bool is_mix = list_id.rfind("RD", 0) == 0;
    Args args{full ? "-i" : "--flat-playlist"};
    if (is_playlist) {
        args.push_back("--yes-playlist");
        if (!full && is_mix) {
            args.push_back("--playlist-end");
            args.push_back("100");
            L("youtube: capping infinite Mix %s to 100 tracks", url.c_str());
        }
    }
    args.insert(args.end(), {"-J", "--", url});
    run(ytdlp_args(args), text, full ? 900000 : (is_mix ? 90000 : 180000), &code, &err);
    Json root;
    JsonParser parser{text.data(), text.data() + text.size()};
    if (text.empty() || code != 0 || !parser.value(root) || root.kind != Json::Obj) {
        const std::string detail = trim_last_line(err);
        if (!detail.empty())
            L("youtube: failed to read %s (code %d: %s)", url.c_str(), code, detail.c_str());
        else
            L("youtube: failed to read %s (code %d, %zu bytes)", url.c_str(), code, text.size());
        return out;
    }
    if (name) *name = root.s("title");
    bool untitled = false;
    if (const Json* entries = root.get("entries"); entries && entries->kind == Json::Arr) {
        for (const Json& entry : entries->arr) {
            if (entry.kind != Json::Obj) continue;
            YtTrack track = track_from(entry);
            if (soundcloud_track(track.id)) {
                untitled = untitled || track.title.empty();
                out.push_back(std::move(track));
            } else if (track.id.size() == 11 && track.title != "[Deleted video]" && track.title != "[Private video]") {
                out.push_back(std::move(track));
            }
        }
    } else {
        YtTrack track = track_from(root);
        if (!track.id.empty()) out.push_back(std::move(track));
    }
    if (untitled && !full && !g_quit) {
        L("youtube: SoundCloud only gave track numbers for %s; reading each song's name", url.c_str());
        std::string full_name;
        auto named = list(url, &full_name, true);
        if (!named.empty()) {
            if (name && !full_name.empty()) *name = full_name;
            return named;
        }
    }
    return out;
}

bool valid_id(const std::string& id)
{
    return soundcloud_track(id) || (id.size() == 11 &&
           id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos);
}

// ---- disk cache -----------------------------------------------------------------------------------
void prune_cache()
{
    struct File { fs::path path; std::string id; std::uintmax_t size; fs::file_time_type used; };
    std::vector<File> files;
    std::uintmax_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(platform::path(g_cache), ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec || !fs::is_regular_file(status) || fs::is_symlink(status)) { ec.clear(); continue; }
        const std::string name = it->path().filename().string();
        const auto dot = name.find('.');
        if (dot == std::string::npos) continue;
        const std::string id = name.substr(0, dot);
        if (!valid_id(id)) continue;
        const std::string ext = name.substr(dot + 1);
        if (ext != "webm" && ext != "m4a" && ext != "mp4" && ext != "opus" && ext != "ogg" && ext != "mp3" && ext != "aac") continue;
        const std::uintmax_t size = it->file_size(ec);
        if (ec) { ec.clear(); continue; }
        const auto used = it->last_write_time(ec);
        if (ec) { ec.clear(); continue; }
        files.push_back({it->path(), id, size, used});
        total += size;
    }
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used < b.used; });
    for (const File& file : files) {
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_quit || !g_cache_mb || total <= (static_cast<std::uintmax_t>(g_cache_mb) << 20)) break;
        if (g_pinned.count(file.id)) { g_deferred_prune = true; continue; }
        std::error_code remove_error;
        const std::uintmax_t size = fs::file_size(file.path, remove_error);
        if (!remove_error && fs::remove(file.path, remove_error) && !remove_error) total -= size;
    }
}

unsigned long long file_size(const std::wstring& path)
{
    std::error_code ec;
    const auto size = fs::file_size(platform::path(path), ec);
    return ec ? 0 : static_cast<unsigned long long>(size);
}

void touch(const std::wstring& path)
{
    std::error_code ec;
    fs::last_write_time(platform::path(path), fs::file_time_type::clock::now(), ec);
}

unsigned long long preload_limit()
{
    unsigned long long limit = (static_cast<unsigned long long>(g_cache_mb) << 20) / 20 * 19;
    if (g_pre.mode == 2) limit = std::min(limit, static_cast<unsigned long long>(std::max(0, g_pre.mb)) << 20);
    return limit;
}

bool preload_pending()
{
    return g_pre.mode && !g_pre.done && g_cache_mb && g_ready && g_pre.pos < g_pre.ids.size();
}

void finish_preload(const char* why)
{
    if (g_pre.done) return;
    g_pre.done = true;
    L("youtube: preload of %s finished (%s): %d song(s) ready, %.0f MiB; back to the usual few songs ahead",
      g_pre.source.c_str(), why, g_pre.count, g_pre.bytes / 1048576.0);
}

std::string next_preload()
{
    for (;;) {
        std::string id;
        unsigned gen;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (g_quit || !g_queue.empty() || g_prune || !preload_pending()) return {};
            id = g_pre.ids[g_pre.pos];
            gen = g_pre.gen;
        }
        std::wstring have;
        bool skip = !valid_id(id) || server_songs(id);
        {
            std::lock_guard<std::mutex> lock(g_mu);
            skip = skip || g_pre.failed.count(id);
        }
        const bool cached = !skip && yt_cached(id, have);
        if (cached) touch(have);
        const unsigned long long size = cached ? file_size(have) : 0;
        std::lock_guard<std::mutex> lock(g_mu);
        if (gen != g_pre.gen) continue;
        if (!skip && !cached) {
            if (g_pre.count && g_pre.bytes + (g_pre.bytes / g_pre.count) > preload_limit()) {
                finish_preload("size limit reached");
                return {};
            }
            g_downloading = id;
            return id;
        }
        ++g_pre.pos;
        if (cached) { ++g_pre.count; g_pre.bytes += size; }
        if (g_pre.mode == 1 && g_pre.count >= g_pre.songs) finish_preload("song count reached");
        else if (g_pre.bytes >= preload_limit()) finish_preload("size limit reached");
        else if (g_pre.pos >= g_pre.ids.size()) finish_preload("no more songs in the source");
    }
}

void cacher()
{
    for (;;) {
        std::string id;
        bool preload = false;
        {
            std::unique_lock<std::mutex> lock(g_mu);
            g_cv.wait(lock, [] { return g_quit || g_prune || !g_queue.empty() || preload_pending(); });
            if (g_quit) return;
            if (g_prune) {
                g_prune = false;
                g_deferred_prune = false;
                lock.unlock();
                prune_cache();
                continue;
            }
            if (!g_queue.empty()) {
                id = g_queue.front();
                g_queue.pop_front();
                g_downloading = id;
            }
        }
        if (id.empty()) {
            id = next_preload();
            if (id.empty()) continue;
            preload = true;
        }
        struct Done { ~Done() { std::lock_guard<std::mutex> lock(g_mu); g_downloading.clear(); } } done;
        std::wstring have;
        if (yt_cached(id, have)) continue;
        std::string out;
        int code = 1;
        const auto started = platform::ticks();
        const std::string output = (platform::path(g_cache) / (id + ".%(ext)s")).string();
        run(ytdlp_args({"-f", "bestaudio/best", "--no-playlist", "--no-mtime", "-o", output, "--", yt_page_url(id)}),
            out, 600000, &code);
        const double seconds = (platform::ticks() - started) / 1000.0;
        if (yt_cached(id, have)) {
            L("youtube: saved %s%s in %.1f s (%.1f MiB)", id.c_str(), preload ? " (preload)" : "", seconds,
              file_size(have) / 1048576.0);
            prune_cache();
        } else {
            L("youtube: couldn't save %s%s (yt-dlp exit code %d after %.1f s)", id.c_str(), preload ? " (preload)" : "",
              code, seconds);
            if (preload) {
                std::lock_guard<std::mutex> lock(g_mu);
                g_pre.failed.insert(id);
                if (g_pre.pos < g_pre.ids.size() && g_pre.ids[g_pre.pos] == id) ++g_pre.pos;
                if (!g_pre.done && g_pre.pos >= g_pre.ids.size()) finish_preload("no more songs in the source");
            }
        }
    }
}

std::string single_video_id(const std::string& url)
{
    if (url.find("list=") != std::string::npos) return {};
    size_t at = std::string::npos;
    for (const char* key : {"?v=", "&v=", "youtu.be/", "/shorts/"})
        if (const size_t pos = url.find(key); pos != std::string::npos) { at = pos + std::strlen(key); break; }
    if (at == std::string::npos || at + 11 > url.size()) return {};
    const std::string id = url.substr(at, 11);
    return valid_id(id) ? id : std::string();
}

void setup(std::vector<std::string> urls, std::function<void(int, std::vector<YtTrack>)> on_list)
{
    auto activate_tools = [] {
        if (!ensure_tools()) return false;
        g_ready = true;
        g_cv.notify_all();
        return true;
    };
    bool tools = activate_tools();
    if (!tools) {
        L("youtube: the tools aren't available, so the YouTube playlists can't play (see the lines above)");
        for (size_t i = 0; i < urls.size(); ++i) on_list(static_cast<int>(i), {});
    } else {
        for (size_t i = 0; i < urls.size() && !g_quit; ++i) {
            L("youtube: reading %s", urls[i].c_str());
            auto tracks = list(urls[i]);
            L("youtube: %zu song(s) in %s", tracks.size(), urls[i].c_str());
            on_list(static_cast<int>(i), std::move(tracks));
        }
    }
    for (;;) {
        AddJob job;
        {
            std::unique_lock<std::mutex> lock(g_add_mu);
            g_add_cv.wait(lock, [] { return g_quit || !g_add.empty(); });
            if (g_quit) return;
            job = std::move(g_add.front());
            g_add.pop_front();
        }
        std::string name;
        std::vector<YtTrack> tracks;
        if (!tools && job.retry_tools) tools = activate_tools();
        if (tools) {
            if (const std::string id = single_video_id(job.url); !id.empty()) yt_prefetch({id});
            L("youtube: reading added link %s", job.url.c_str());
            tracks = list(job.url, &name);
            L("youtube: %zu song(s) in %s", tracks.size(), job.url.c_str());
        }
        job.done(std::move(tracks), std::move(name));
    }
}

} // namespace

namespace {
// yt-dlp accepts only YouTube's own language codes (case-sensitive) and stops with an error on
// any other (#138): a Windows or POSIX locale has to be matched to one of these or left out.
constexpr std::string_view kYoutubeLangs[] = {
    "af", "az", "id", "ms", "bs", "ca", "cs", "da", "de", "et", "en-IN", "en-GB", "en", "es",
    "es-419", "es-US", "eu", "fil", "fr", "fr-CA", "gl", "hr", "zu", "is", "it", "sw", "lv", "lt",
    "hu", "nl", "no", "uz", "pl", "pt-PT", "pt", "ro", "sq", "sk", "sl", "sr-Latn", "fi", "sv", "vi",
    "tr", "be", "bg", "ky", "kk", "mk", "mn", "ru", "sr", "uk", "el", "hy", "iw", "ur", "ar", "fa",
    "ne", "mr", "hi", "as", "bn", "pa", "gu", "or", "ta", "te", "kn", "ml", "si", "th", "lo", "my",
    "ka", "am", "km", "zh-CN", "zh-TW", "zh-HK", "ja", "ko"
};

bool youtube_lang_known(std::string_view code)
{
    for (const std::string_view candidate : kYoutubeLangs)
        if (candidate == code) return true;
    return false;
}
} // namespace

// POSIX locale ("zh_TW.UTF-8", "he_IL.UTF-8", "sr_RS.UTF-8@latin") as one of YouTube's language
// codes, or empty for English / an unknown language.
std::string youtube_lang_code(const std::string& locale_tag)
{
    std::string body = locale_tag, modifier;
    if (const size_t at = body.find('@'); at != std::string::npos) {
        modifier = body.substr(at + 1);
        body.resize(at);
    }
    if (const size_t dot = body.find('.'); dot != std::string::npos) body.resize(dot);
    for (char& ch : body)
        if (ch == '_') ch = '-';
    std::vector<std::string> part;
    for (size_t at = 0; at <= body.size();) {
        const size_t dash = std::min(body.find('-', at), body.size());
        part.push_back(body.substr(at, dash - at));
        at = dash + 1;
    }
    if (part.empty() || part[0].empty()) return {};
    std::string lang = part[0];
    for (char& ch : lang) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    std::string script, region;
    for (size_t i = 1; i < part.size(); ++i) {
        if (part[i].size() == 4) {
            script = part[i];
            for (char& ch : script) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            script[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(script[0])));
        } else if (part[i].size() == 2 || part[i].size() == 3) {
            region = part[i];
            for (char& ch : region) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        }
    }
    if (script.empty() && modifier.size() == 5) {
        std::string mod = modifier;
        for (char& ch : mod) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (mod == "latin") script = "Latn";
    }
    std::string code;
    if (lang == "zh") {
        if (region == "HK") code = "zh-HK";
        else if (region == "TW" || region == "MO" || script == "Hant") code = "zh-TW";
        else code = "zh-CN";
    } else if (lang == "he") code = "iw";
    else if (lang == "nb" || lang == "nn") code = "no";
    else if (lang == "sr" && script == "Latn") code = "sr-Latn";
    else if (lang == "pt" && region == "PT") code = "pt-PT";
    else if (lang == "fr" && region == "CA") code = "fr-CA";
    else if (lang == "es" && region == "US") code = "es-US";
    else if (lang == "es" && !region.empty() && region != "ES") code = "es-419";
    else if (lang == "tl") code = "fil";
    else code = lang;
    if (code.empty() || code == "en" || !youtube_lang_known(code)) return {};
    return code;
}

void yt_cache_init(const std::wstring& dir, int mb)
{
    if (g_cacher.joinable()) return;
    g_cache = platform::path_text(platform::path(dir) / "cache");
    g_cache_mb = std::max(0, mb);
    g_quit = false;
    std::error_code ec;
    fs::create_directories(platform::path(g_cache), ec);
    g_cacher = std::thread(cacher);
}

void yt_set_cache_limit(int mb)
{
    std::lock_guard<std::mutex> lock(g_mu);
    mb = std::max(0, mb);
    if (mb == g_cache_mb) return;
    g_cache_mb = mb;
    g_prune = mb > 0;
    if (!mb) g_queue.clear();
    ++g_pre.gen;
    g_pre.pos = 0;
    g_pre.count = 0;
    g_pre.bytes = 0;
    g_cv.notify_all();
}

void yt_set_preload(int mode, int songs, int mb)
{
    std::lock_guard<std::mutex> lock(g_mu);
    mode = std::clamp(mode, 0, 2);
    if (mode == g_pre.mode && songs == g_pre.songs && mb == g_pre.mb) return;
    g_pre.mode = mode;
    g_pre.songs = std::max(1, songs);
    g_pre.mb = std::max(0, mb);
    g_pre.pos = 0;
    g_pre.count = 0;
    g_pre.bytes = 0;
    ++g_pre.gen;
    g_pre.done = !mode || g_pre.ids.empty();
    if (!g_pre.done) L("youtube: preloading %s (%s)", g_pre.source.c_str(),
                       mode == 1 ? std::to_string(g_pre.songs).c_str() : std::to_string(g_pre.mb).c_str());
    g_cv.notify_all();
}

void yt_preload(const std::string& source, const std::vector<std::string>& all)
{
    std::vector<std::string> upcoming;
    upcoming.reserve(all.size());
    for (const auto& id : all) if (valid_id(id) && !server_songs(id)) upcoming.push_back(id);
    std::lock_guard<std::mutex> lock(g_mu);
    if (source == g_pre.source) {
        if (g_pre.done) return;
        g_pre.ids = upcoming;
        g_pre.pos = 0;
        g_pre.count = 0;
        g_pre.bytes = 0;
        ++g_pre.gen;
        g_cv.notify_all();
        return;
    }
    g_pre.source = source;
    g_pre.ids = upcoming;
    g_pre.pos = 0;
    g_pre.count = 0;
    g_pre.bytes = 0;
    ++g_pre.gen;
    g_pre.done = !g_pre.mode || !g_cache_mb || upcoming.empty();
    if (!g_pre.done) L("youtube: preloading %s (%s)", source.c_str(),
                       g_pre.mode == 1 ? std::to_string(g_pre.songs).c_str() : std::to_string(g_pre.mb).c_str());
    g_cv.notify_all();
}

void yt_pin_cache(const std::string& id, bool pin)
{
    std::lock_guard<std::mutex> lock(g_mu);
    if (pin) ++g_pinned[id];
    else if (auto it = g_pinned.find(id); it != g_pinned.end() && --it->second == 0) {
        g_pinned.erase(it);
        if (g_deferred_prune && g_cache_mb) { g_prune = true; g_cv.notify_one(); }
    }
}

void yt_start(LogFn log, const YtConfig& cfg, std::vector<std::string> urls,
              std::function<void(int, std::vector<YtTrack>)> on_list)
{
    g_log = log;
    g_cfg = cfg;
    g_tools = platform::path_text(platform::path(cfg.dir) / "tools");
    yt_cache_init(cfg.dir, cfg.cache_mb);
    g_quit = false;
    g_started = true;
    g_setup = std::thread(setup, std::move(urls), std::move(on_list));
}

bool yt_started() { return g_started; }

std::string yt_page_url(const std::string& id)
{
    if (soundcloud_track(id)) return "https://api.soundcloud.com/tracks/" + id.substr(3);
    return "https://www.youtube.com/watch?v=" + id;
}

void yt_add(const std::string& url, std::function<void(std::vector<YtTrack>, std::string)> done, bool retry_tools)
{
    {
        std::lock_guard<std::mutex> lock(g_add_mu);
        g_add.push_back({url, std::move(done), retry_tools});
    }
    g_add_cv.notify_all();
}

void yt_stop()
{
    {
        std::scoped_lock lock(g_mu, g_add_mu);
        g_quit = true;
    }
    g_cv.notify_all();
    g_add_cv.notify_all();
    if (g_setup.joinable()) g_setup.join();
    if (g_cacher.joinable()) g_cacher.join();
    g_ready = false;
    g_started = false;
    std::lock_guard<std::mutex> lock(g_mu);
    g_queue.clear();
    g_downloading.clear();
    g_prune = g_deferred_prune = false;
    g_pre.source.clear();
    g_pre.ids.clear();
    g_pre.done = true;
    ++g_pre.gen;
}

bool yt_tools_ready() { return g_ready; }

bool yt_cached(const std::string& id, std::wstring& path)
{
    path.clear();
    if (SongCache* songs = server_songs(id)) return songs->cached(id, path);
    if (!valid_id(id) || g_cache.empty()) return false;
    std::error_code ec;
    const std::string prefix = id + ".";
    for (fs::directory_iterator it(platform::path(g_cache), ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec || !fs::is_regular_file(status) || fs::is_symlink(status)) { ec.clear(); continue; }
        const std::string name = it->path().filename().string();
        if (name.rfind(prefix, 0) != 0 || name.ends_with(".part") || name.ends_with(".ytdl") || name.ends_with(".temp") ||
            name.ends_with(".download") || name.find(".part-") != std::string::npos || it->file_size(ec) == 0 || ec) {
            ec.clear();
            continue;
        }
        path = platform::path_text(it->path());
        return true;
    }
    return false;
}

bool yt_downloading(const std::string& id)
{
    if (SongCache* songs = server_songs(id)) return songs->downloading(id);
    if (id.empty() || !g_ready) return false;
    std::lock_guard<std::mutex> lock(g_mu);
    return g_downloading == id || std::find(g_queue.begin(), g_queue.end(), id) != g_queue.end();
}

void yt_prefetch(const std::vector<std::string>& ids)
{
    std::vector<std::pair<SongCache*, std::vector<std::string>>> servers;
    std::vector<std::string> youtube;
    for (const auto& id : ids) {
        SongCache* songs = server_songs(id);
        if (!songs) { if (valid_id(id)) youtube.push_back(id); continue; }
        auto it = std::find_if(servers.begin(), servers.end(), [&](const auto& s) { return s.first == songs; });
        if (it == servers.end()) it = servers.insert(servers.end(), {songs, {}});
        it->second.push_back(id);
    }
    for (const auto& [songs, tracks] : servers) songs->prefetch(tracks);
    if (youtube.empty() || !g_ready) return;
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_cache_mb || g_quit) return;
    for (const auto& id : youtube)
        if (std::find(g_queue.begin(), g_queue.end(), id) == g_queue.end()) g_queue.push_back(id);
    while (g_queue.size() > 4) g_queue.pop_front();
    g_cv.notify_all();
}

struct PcmState {
    pid_t ffmpeg = -1, ytdlp = -1;
    pid_t ffmpeg_group = -1, ytdlp_group = -1;
    int fd = -1, err_fd = -1;      // output and ffmpeg stderr pipes
    bool ffmpeg_host = false;
    bool ytdlp_host = false;
    bool told = false;             // already reported why there is no sound
    bool ffmpeg_reaped = false;
    int ffmpeg_status = 0;
    uint64_t frames_read = 0;
    std::atomic<bool> stop{false};
    std::mutex err_mu;
    std::string errors;            // recent ffmpeg / yt-dlp error text, bounded
    std::thread feeder;
};

void append_error_text(std::string& dst, const char* data, size_t size)
{
    constexpr size_t kMax = 2048;
    for (size_t i = 0; i < size && dst.size() < kMax; ++i) {
        const char ch = data[i];
        if (ch == '\r' || ch == '\n' || ch == '\t') {
            if (!dst.empty() && dst.back() != ' ') dst.push_back(' ');
        } else {
            dst.push_back(ch);
        }
    }
}

void drain_ffmpeg_errors(PcmState* state)
{
    if (!state || state->err_fd < 0) return;
    char buffer[2048];
    for (;;) {
        const ssize_t got = ::read(state->err_fd, buffer, sizeof buffer);
        if (got > 0) {
            std::lock_guard<std::mutex> lock(state->err_mu);
            append_error_text(state->errors, buffer, static_cast<size_t>(got));
            continue;
        }
        if (got < 0 && errno == EINTR) continue;
        break;
    }
}

std::string take_error_text(PcmState* state)
{
    std::lock_guard<std::mutex> lock(state->err_mu);
    std::string out = std::move(state->errors);
    state->errors.clear();
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool reap_ffmpeg(PcmState* state)
{
    if (!state) return false;
    if (state->ffmpeg_reaped) return true;
    if (state->ffmpeg <= 0) return false;
    int status = 0;
    if (!reap(state->ffmpeg, &status)) return false;
    state->ffmpeg_group = -1;
    state->ffmpeg_reaped = true;
    state->ffmpeg_status = status;
    return true;
}

// A song gave no sound at all: say ffmpeg's exit code and its error messages (the first few times).
void tell_no_sound(PcmState* state)
{
    if (!state || state->told) return;
    state->told = true;
    drain_ffmpeg_errors(state);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    do {
        if (reap_ffmpeg(state)) break;
        if (state->ffmpeg <= 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) >= 5) return;
    const std::string text = take_error_text(state);
    if (state->ffmpeg_reaped) {
        const int status = state->ffmpeg_status;
        const int code = WIFEXITED(status) ? WEXITSTATUS(status)
                       : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1;
        L("youtube: ffmpeg gave no sound (exit code %d)%s%s", code, text.empty() ? "" : ": ", text.c_str());
    } else {
        L("youtube: ffmpeg gave no sound%s%s", text.empty() ? "" : ": ", text.c_str());
    }
}

void feed_audio(int output, int errors, int sink, std::atomic<bool>* stop, PcmState* state)
{
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &block, nullptr);
    for (int fd : {output, errors}) {
        const int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    bool out_open = output >= 0, err_open = errors >= 0;
    char buffer[16384];
    while ((out_open || err_open) && !stop->load(std::memory_order_acquire)) {
        pollfd fds[2] = {{out_open ? output : -1, POLLIN | POLLHUP, 0},
                         {err_open ? errors : -1, POLLIN | POLLHUP, 0}};
        const int ready = poll(fds, 2, 50);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) continue;
        for (int which = 0; which < 2; ++which) {
            bool& open = which == 0 ? out_open : err_open;
            if (!open || fds[which].fd < 0) continue;
            for (;;) {
                const ssize_t got = read(fds[which].fd, buffer, sizeof buffer);
                if (got > 0) {
                    if (which == 0) {
                        size_t sent = 0;
                        while (sent < static_cast<size_t>(got)) {
                            const ssize_t wrote = write(sink, buffer + sent, static_cast<size_t>(got) - sent);
                            if (wrote > 0) { sent += static_cast<size_t>(wrote); continue; }
                            if (wrote < 0 && errno == EINTR) continue;
                            out_open = false;
                            break;
                        }
                        if (!out_open) break;
                    } else if (state) {
                        std::lock_guard<std::mutex> lock(state->err_mu);
                        append_error_text(state->errors, buffer, static_cast<size_t>(got));
                    }
                    continue;
                }
                if (got == 0) open = false;
                else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) open = false;
                break;
            }
        }
    }
    if (output >= 0) close(output);
    if (errors >= 0) close(errors);
    if (sink >= 0) close(sink);
}

bool PcmProcess::start(const std::string& input, double start_seconds, bool is_page, bool background, bool live)
{
    stop();
    std::string ffmpeg_bin = get_ffmpeg_path();
    if (ffmpeg_bin.empty()) {
        const fs::path local = tool_path("ffmpeg");
        if (executable(local)) {
            ffmpeg_bin = local.string();
            set_ffmpeg_path(ffmpeg_bin);
        }
    }
    if (ffmpeg_bin.empty()) {
        ffmpeg_bin = on_path("ffmpeg");
        if (!ffmpeg_bin.empty()) set_ffmpeg_path(ffmpeg_bin);
    }
    if (ffmpeg_bin.empty()) {
        static std::atomic<int> told{0};
        if (told++ < 3) L("youtube: ffmpeg is not available (install ffmpeg or place ffmpeg in the mod's tools folder)");
        return false;
    }
    int output[2], input_pipe[2] = {-1, -1}, error_pipe[2] = {-1, -1};
    if (pipe2(output, O_CLOEXEC) != 0) return false;
    if (pipe2(error_pipe, O_CLOEXEC) != 0) {
        close(output[0]); close(output[1]);
        return false;
    }
    if (is_page && pipe2(input_pipe, O_CLOEXEC) != 0) {
        close(output[0]); close(output[1]);
        close(error_pipe[0]); close(error_pipe[1]);
        return false;
    }
    auto state = std::make_unique<PcmState>();
    const bool network_page = is_page && platform::host_programs_available();
    platform::StartedProgram hosted{};
    if (network_page) {
        const int error = platform::start_host_program(
            ytdlp_args({"-q", "-f", "bestaudio/best", "--no-playlist", "-o", "-", "--", input}),
            -1, 0, true, hosted);
        if (error != 0) {
            close(output[0]); close(output[1]); close(input_pipe[0]); close(input_pipe[1]);
            close(error_pipe[0]); close(error_pipe[1]);
            return false;
        }
        state->ytdlp = static_cast<pid_t>(hosted.pid);
        state->ytdlp_host = true;
    } else if (is_page) {
        state->ytdlp = spawn_process(ytdlp_args({"-q", "-f", "bestaudio/best", "--no-playlist", "-o", "-", "--", input}),
                                     -1, input_pipe[1], -1, background);
        state->ytdlp_group = state->ytdlp;
        if (state->ytdlp <= 0) {
            close(output[0]); close(output[1]); close(input_pipe[0]); close(input_pipe[1]);
            close(error_pipe[0]); close(error_pipe[1]);
            return false;
        }
    }
    Args ffmpeg{ffmpeg_bin, "-hide_banner", "-loglevel", "error", "-nostdin"};
    if (live && (input.rfind("http://", 0) == 0 || input.rfind("https://", 0) == 0))
        ffmpeg.insert(ffmpeg.end(), {"-rw_timeout", "10000000"});
    if (start_seconds > 0.05) {
        char seconds[32];
        std::snprintf(seconds, sizeof seconds, "%.3f", start_seconds);
        ffmpeg.insert(ffmpeg.end(), {"-ss", seconds});
    }
    ffmpeg.insert(ffmpeg.end(), {"-i", is_page ? "pipe:0" : input, "-vn", "-f", "s16le", "-ac", "2", "-ar", "48000", "pipe:1"});
    if (live && !is_page && platform::host_programs_available()) {
        // The game runs in a network-isolated namespace: a live stream must be fetched by the
        // host's network-capable program helper, not by a direct child of the game process.
        close(output[0]); close(output[1]);
        close(error_pipe[0]); close(error_pipe[1]);
        const int error = platform::start_host_program(ffmpeg, -1, 0, true, hosted);
        if (error != 0) {
            static std::atomic<int> told{0};
            if (told++ < 3) L("youtube: couldn't start ffmpeg through the host helper (error %d)", error);
            return false;
        }
        if (hosted.output < 0 || hosted.errors < 0) {
            platform::close_started(hosted);
            return false;
        }
        state->ffmpeg_host = true;
        state->fd = hosted.output;
        state->err_fd = hosted.errors;
        const int flags = fcntl(state->err_fd, F_GETFL, 0);
        if (flags >= 0) fcntl(state->err_fd, F_SETFL, flags | O_NONBLOCK);
        state_ = state.release();
        started_ms_ = platform::ticks();
        last_audio_ms_ = started_ms_;
        has_sound_ = false;
        return true;
    }
    state->ffmpeg = spawn_process(ffmpeg, is_page ? input_pipe[0] : -1, output[1], error_pipe[1], background);
    state->ffmpeg_group = state->ffmpeg;
    close(output[1]);
    close(error_pipe[1]);
    if (state->ffmpeg <= 0) {
        close(output[0]);
        close(error_pipe[0]);
        static std::atomic<int> told{0};
        if (told++ < 3) L("youtube: couldn't start ffmpeg");
        if (is_page) { close(input_pipe[0]); close(input_pipe[1]); }
        if (network_page) {
            // The host helper owns and reaps this process; closing its pipes ends it.
            // Never signal the bare PID: it may already belong to another process.
            platform::close_started(hosted);
            state->ytdlp = -1;
        } else if (state->ytdlp > 0) {
            terminate(state->ytdlp, state->ytdlp_group);
        }
        return false;
    }
    if (is_page) close(input_pipe[0]);
    {
        const int flags = fcntl(error_pipe[0], F_GETFL, 0);
        if (flags >= 0) fcntl(error_pipe[0], F_SETFL, flags | O_NONBLOCK);
    }
    state->err_fd = error_pipe[0];
    if (network_page) {
        const int yt_out = hosted.output, yt_err = hosted.errors;
        hosted.output = hosted.errors = -1;
        platform::close_started(hosted);
        state->feeder = std::thread(feed_audio, yt_out, yt_err, input_pipe[1], &state->stop, state.get());
    } else if (is_page) {
        close(input_pipe[1]);
    }
    state->fd = output[0];
    state_ = state.release();
    started_ms_ = platform::ticks();
    last_audio_ms_ = started_ms_;
    has_sound_ = false;
    return true;
}

bool PcmProcess::ready()
{
    auto* state = static_cast<PcmState*>(state_);
    if (!state || has_sound_) return true;
    drain_ffmpeg_errors(state);
    int available = 0;
    constexpr int kReadyBytes = 32768; // ~170 ms of 48 kHz stereo s16 PCM (half a default Linux pipe)
    if (ioctl(state->fd, FIONREAD, &available) != 0 || available >= kReadyBytes ||
        (available > 0 && platform::ticks() - started_ms_ > 8000) || reap_ffmpeg(state)) {
        has_sound_ = true;
        return true;
    }
    if (platform::ticks() - started_ms_ > 60000) {
        L("youtube: no sound after a minute, giving up on this song");
        stop();
        return true;
    }
    return false;
}

bool PcmProcess::ready_stream(size_t frames)
{
    auto* state = static_cast<PcmState*>(state_);
    if (!state) return true;
    drain_ffmpeg_errors(state);
    int available = 0;
    const bool have_available = ioctl(state->fd, FIONREAD, &available) == 0;
    if (!have_available || available >= static_cast<int>(std::min<size_t>(frames, 1u << 20) * 4) ||
        reap_ffmpeg(state))
        return true;
    if (available > 0) last_audio_ms_ = platform::ticks();
    pollfd pfd{state->fd, POLLIN, 0};
    const int ready = poll(&pfd, 1, 0);
    if (ready > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) return true;
    if (ready > 0 && (pfd.revents & POLLIN)) last_audio_ms_ = platform::ticks();
    if (platform::ticks() - last_audio_ms_ > 60000) {
        L("custom-radio: live stream produced no audio for a minute, reconnecting");
        stop();
        return true;
    }
    return false;
}

bool PcmProcess::discard(uint64_t& frames)
{
    auto* state = static_cast<PcmState*>(state_);
    if (!state) { frames = 0; return false; }
    char buffer[65536];
    drain_ffmpeg_errors(state);
    while (frames) {
        int available = 0;
        if (ioctl(state->fd, FIONREAD, &available) != 0) { frames = 0; return false; }
        if (available < 4) {
            drain_ffmpeg_errors(state);
            pollfd pfd{state->fd, POLLIN, 0};
            if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) {
                // Writer closed the pipe with no full frame left (EOF).
                if (!has_sound_) tell_no_sound(state);
                frames = 0;
                return false;
            }
            return true;
        }
        size_t want = static_cast<size_t>(std::min<uint64_t>(std::min<uint64_t>(available, sizeof buffer), frames * 4));
        want -= want % 4;
        size_t got = 0;
        while (got < want) {
            const ssize_t n = ::read(state->fd, buffer + got, want - got);
            if (n > 0) { got += static_cast<size_t>(n); continue; }
            if (n < 0 && errno == EINTR) continue;
            frames = 0;
            return false;
        }
        has_sound_ = true;
        last_audio_ms_ = platform::ticks();
        drain_ffmpeg_errors(state);
        frames -= std::min<uint64_t>(frames, got / 4);
    }
    return true;
}

size_t PcmProcess::read(int16_t* out, size_t frames)
{
    auto* state = static_cast<PcmState*>(state_);
    if (!state || !out || !frames) return 0;
    char* bytes = reinterpret_cast<char*>(out);
    const size_t wanted = frames * 4;
    size_t got = 0;
    while (got < wanted) {
        drain_ffmpeg_errors(state);
        pollfd fds[2] = {{state->fd, POLLIN | POLLHUP | POLLERR, 0},
                         {state->err_fd, POLLIN | POLLHUP | POLLERR, 0}};
        const int ready = poll(fds, 2, 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) continue;
        if (fds[1].revents) drain_ffmpeg_errors(state);
        if (!(fds[0].revents & (POLLIN | POLLHUP | POLLERR))) continue;
        const ssize_t n = ::read(state->fd, bytes + got, wanted - got);
        if (n > 0) { got += static_cast<size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        break;
    }
    if (got) {
        has_sound_ = true;
        last_audio_ms_ = platform::ticks();
        state->frames_read += got / 4;
    } else if (state->frames_read == 0) {
        tell_no_sound(state);
    }
    return got / 4;
}

void PcmProcess::stop()
{
    auto* state = static_cast<PcmState*>(state_);
    if (!state) return;
    state_ = nullptr;
    state->stop.store(true, std::memory_order_release);
    if (state->ffmpeg_host) {
        // The host helper owns and reaps the live ffmpeg; closing its pipes ends it.
        state->ffmpeg = -1;
    } else if (state->ffmpeg > 0) {
        terminate(state->ffmpeg, state->ffmpeg_group);
    }
    if (state->ytdlp_host) {
        // The hosted yt-dlp belongs to PengVIn's helper, which reaps it after the
        // output pipes close. Signalling its bare PID could hit an unrelated process.
        if (state->feeder.joinable()) state->feeder.join();
        state->ytdlp = -1;
    } else if (state->ytdlp > 0) {
        terminate(state->ytdlp, state->ytdlp_group);
    }
    if (state->fd >= 0) close(state->fd);
    if (state->err_fd >= 0) close(state->err_fd);
    delete state;
}

} // namespace fm
