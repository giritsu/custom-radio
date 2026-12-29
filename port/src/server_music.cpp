// server_music.cpp -- HTTP and the song cache shared by the music servers (Linux).
#include "server_music.hpp"
#include "plex.hpp"
#include "subsonic.hpp"
#include "platform/base.hpp"
#include "platform/programs.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <signal.h>
#include <system_error>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace fm {
namespace server {

std::wstring widen(const std::string& s)
{
    try { return platform::widen(s); }
    catch (const std::range_error&) {
        // Network text is not necessarily valid UTF-8. Replacement is safe for IDs and log text.
        std::wstring out;
        out.reserve(s.size());
        for (const unsigned char c : s) out.push_back(c < 0x80 ? static_cast<wchar_t>(c) : L'\uFFFD');
        return out;
    }
}

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string url_encode(const std::string& s)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (const unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else {
            out += '%';
            out += digits[c >> 4];
            out += digits[c & 15];
        }
    }
    return out;
}
namespace {

bool private_host(std::string host)
{
    host = lower(std::move(host));
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    if (host == "localhost") return true;
    std::array<unsigned char, 16> address{};
    if (inet_pton(AF_INET, host.c_str(), address.data()) == 1) {
        const unsigned a = address[0], b = address[1];
        return a == 127 || a == 10 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31) ||
               (a == 169 && b == 254);
    }
    if (inet_pton(AF_INET6, host.c_str(), address.data()) == 1) {
        if (IN6_IS_ADDR_LOOPBACK(address.data()) || IN6_IS_ADDR_LINKLOCAL(address.data())) return true;
        return (address[0] & 0xfe) == 0xfc; // RFC 4193 unique-local addresses
    }
    return false;
}

bool private_url(const std::string& url)
{
    CURLU* parsed = curl_url();
    if (!parsed) return false;
    char* host = nullptr;
    const bool ok = curl_url_set(parsed, CURLUPART_URL, url.c_str(), 0) == CURLUE_OK &&
                    curl_url_get(parsed, CURLUPART_HOST, &host, 0) == CURLUE_OK && host &&
                    private_host(host);
    if (host) curl_free(host);
    curl_url_cleanup(parsed);
    return ok;
}

bool pump_program(platform::StartedProgram& process, std::string& output, const std::atomic<bool>* quit,
                  std::string* errors = nullptr)
{
    if (process.output < 0 || process.errors < 0) return false;
    for (int fd : {process.output, process.errors}) {
        const int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    bool out_open = true, err_open = true;
    char buffer[8192];
    while (out_open || err_open) {
        if (quit && quit->load(std::memory_order_acquire)) {
            if (process.pid > 0) kill(static_cast<pid_t>(process.pid), SIGTERM);
            return false;
        }
        pollfd fds[2] = {{out_open ? process.output : -1, POLLIN | POLLHUP, 0},
                         {err_open ? process.errors : -1, POLLIN | POLLHUP, 0}};
        const int ready = poll(fds, 2, 100);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) continue;
        for (int which = 0; which < 2; ++which) {
            bool& open = which == 0 ? out_open : err_open;
            if (!open || fds[which].fd < 0) continue;
            for (;;) {
                const ssize_t got = read(fds[which].fd, buffer, sizeof buffer);
                if (got > 0) {
                    if (which == 0) output.append(buffer, static_cast<size_t>(got));
                    else if (errors && errors->size() < 2048)
                        errors->append(buffer, std::min<size_t>(static_cast<size_t>(got), 2048 - errors->size()));
                    continue;
                }
                if (got == 0) open = false;
                else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) open = false;
                break;
            }
        }
    }
    return !out_open && !err_open;
}

std::string curl_config_quote(const std::string& value)
{
    std::string out;
    out.reserve(value.size() + 8);
    for (const char ch : value) {
        if (ch == '\\' || ch == '"') out.push_back('\\');
        if (ch == '\r' || ch == '\n') continue;
        out.push_back(ch);
    }
    return out;
}

bool write_all(int fd, const char* data, size_t size)
{
    while (size) {
        const ssize_t wrote = write(fd, data, size);
        if (wrote > 0) { data += wrote; size -= static_cast<size_t>(wrote); continue; }
        if (wrote < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

std::string describe_curl_failure(int exit_code, std::string detail)
{
    for (char& ch : detail)
        if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
    while (!detail.empty() && detail.back() == ' ') detail.pop_back();
    size_t start = 0;
    while (start < detail.size() && detail[start] == ' ') ++start;
    detail.erase(0, start);
    if (detail.size() > 300) detail.resize(300);
    // curl prefixes its stderr with "curl: (N) "; the exit code is already reported.
    const size_t prefix = detail.find(") ");
    if (detail.rfind("curl: (", 0) == 0 && prefix != std::string::npos) detail.erase(0, prefix + 2);
    std::string text = exit_code >= 0 ? "curl exit " + std::to_string(exit_code) : std::string("curl");
    if (!detail.empty()) text += ": " + detail;
    return text;
}

bool program_http_get(const Get& get, std::string* body, const std::wstring& file, unsigned long& status,
                      std::string* error)
{
    status = 0;
    if (!platform::host_programs_available()) return false;
    const std::string url = get.url;
    if (url.empty()) return true;
    std::error_code ec;
    std::filesystem::path temporary;
    std::wstring destination = file;
    if (body) {
        static std::atomic<unsigned> sequence{0};
        const auto dir = std::filesystem::temp_directory_path(ec);
        temporary = (ec ? std::filesystem::path("/tmp") : dir) /
                    ("pengvin-http-" + std::to_string(getpid()) + "-" +
                     std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)));
        destination = platform::path_text(temporary);
    } else if (destination.empty()) {
        return true;
    }
    const std::filesystem::path target = platform::path(destination);
    const std::string agent = platform::narrow(get.agent ? get.agent : L"GTA6CustomRadio/1.0");
    // Credentials (Plex token, Subsonic token/salt in URLs) must not appear in the
    // process list. Curl options that can carry secrets go through --config - on stdin.
    std::string config = "url = \"" + curl_config_quote(url) + "\"\n";
    config += "user-agent = \"" + curl_config_quote(agent) + "\"\n";
    config += "header = \"Accept: application/json\"\n";
    std::string extra;
    try { extra = platform::narrow(get.headers); } catch (const std::range_error&) {}
    for (size_t pos = 0; pos < extra.size();) {
        const size_t end = extra.find_first_of("\r\n", pos);
        std::string line = extra.substr(pos, end == std::string::npos ? end : end - pos);
        if (!line.empty()) config += "header = \"" + curl_config_quote(line) + "\"\n";
        if (end == std::string::npos) break;
        pos = end + 1;
        if (extra[end] == '\r' && pos < extra.size() && extra[pos] == '\n') ++pos;
    }
    std::vector<std::string> args{"curl", "-sS", "--globoff", "--proto", "=http,https",
                                  "--connect-timeout", "8", "--speed-limit", "1", "--speed-time",
                                  std::to_string(std::max(1, get.receive_ms / 1000)),
                                  "--config", "-"};
    if (get.follow_redirects) {
        args.insert(args.end(), {"-L", "--max-redirs", "4", "--proto-redir", "=https"});
    }
    if (get.no_proxy) args.insert(args.end(), {"--noproxy", "*"});
    if (get.lan_any_certificate && private_url(url)) args.push_back("-k");
    args.insert(args.end(), {"-o", target.string(), "-w", "%{http_code} %{exitcode}"});
    int input_pipe[2] = {-1, -1};
    if (pipe2(input_pipe, O_CLOEXEC) != 0) {
        if (body) std::filesystem::remove(temporary, ec);
        return true;
    }
    platform::StartedProgram process;
    if (platform::start_host_program(args, input_pipe[0], 0, true, process) != 0) {
        close(input_pipe[0]);
        close(input_pipe[1]);
        if (body) std::filesystem::remove(temporary, ec);
        return true;
    }
    close(input_pipe[0]);
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &block, &old);
    write_all(input_pipe[1], config.data(), config.size());
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    close(input_pipe[1]);
    std::string output, errors;
    const bool finished = pump_program(process, output, get.quit, &errors);
    platform::close_started(process);
    if (finished) {
        const size_t first = output.find_first_of("0123456789");
        if (first != std::string::npos) {
            status = std::strtoul(output.c_str() + first, nullptr, 10);
            const size_t next = output.find_first_not_of("0123456789", first);
            const size_t ec_digits = next == std::string::npos ? std::string::npos
                                                                : output.find_first_of("0123456789", next);
            const long curl_exit = ec_digits == std::string::npos
                ? -1 : std::strtol(output.c_str() + ec_digits, nullptr, 10);
            if (curl_exit != 0) {
                status = 0;
                if (error) *error = describe_curl_failure(static_cast<int>(curl_exit), std::move(errors));
            }
        } else if (error) {
            *error = "curl wrote no status";
        }
    } else if (error) {
        *error = (get.quit && get.quit->load(std::memory_order_acquire)) ? "cancelled" : "curl could not be started";
    }
    if (status != 200) { // only complete 2xx responses reach callers
        if (body) {
            body->clear();
            std::filesystem::remove(temporary, ec);
        } else if (!target.empty()) {
            std::filesystem::remove(target, ec);
        }
        return true;
    }
    if (body) {
        std::ifstream in(temporary, std::ios::binary);
        if (in) {
            body->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        } else {
            status = 0;
        }
        std::filesystem::remove(temporary, ec);
    }
    return true;
}

struct Receive {
    const Get* get = nullptr;
    std::string* body = nullptr;
    FILE* file = nullptr;
    CURL* curl = nullptr;
};

size_t receive(char* data, size_t size, size_t count, void* opaque)
{
    auto& r = *static_cast<Receive*>(opaque);
    const size_t bytes = size * count;
    if (r.get->quit && r.get->quit->load(std::memory_order_acquire)) return 0;
    if (!bytes) return 0;
    long status = 0;
    curl_easy_getinfo(r.curl, CURLINFO_RESPONSE_CODE, &status);
    // Redirect and error documents are never catalog data or songs (and never part of a tool binary).
    if (status < 200 || status >= 300) return bytes;
    if (r.file) return std::fwrite(data, 1, bytes, r.file) == bytes ? bytes : 0;
    if (r.body) {
        try { r.body->append(data, bytes); } catch (...) { return 0; }
    }
    return bytes;
}

int progress(void* opaque, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    const auto* get = static_cast<const Get*>(opaque);
    return get->quit && get->quit->load(std::memory_order_acquire) ? 1 : 0;
}

} // namespace

unsigned long http_get(const Get& get, std::string* body, const std::wstring& file, std::string* error)
{
    if (error) error->clear();
    if (platform::host_programs_available()) {
        unsigned long status = 0;
        if (program_http_get(get, body, file, status, error)) return status;
    }
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    if (get.url.empty() || (!body && file.empty())) return 0;
    if (body) body->clear();

    const fs::path destination = file.empty() ? fs::path() : platform::path(file);
    FILE* output = nullptr;
    if (!file.empty()) output = std::fopen(destination.c_str(), "wb");
    if (!file.empty() && !output) {
        if (error) *error = "couldn't create the file (disk full or no permission?)";
        return 0;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        if (output) { std::fclose(output); std::error_code ec; fs::remove(destination, ec); }
        if (error) *error = "curl could not start";
        return 0;
    }
    char error_buf[CURL_ERROR_SIZE] = {};
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error_buf);
    Receive receive_data{&get, body, output, curl};
    const std::string agent = platform::narrow(get.agent ? get.agent : L"GTA6CustomRadio/1.0");
    curl_easy_setopt(curl, CURLOPT_URL, get.url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, agent.c_str());
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, get.follow_redirects ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 4L);
    if (get.follow_redirects) curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    if (get.no_proxy) curl_easy_setopt(curl, CURLOPT_PROXY, "");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 8000L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, static_cast<long>(std::max(1, get.receive_ms / 1000)));
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &receive_data);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &receive);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<Get*>(&get));
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &progress);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

    curl_slist* headers = curl_slist_append(nullptr, "Accept: application/json");
    std::vector<std::string> native_headers;
    const std::string extra = platform::narrow(get.headers);
    for (size_t pos = 0; pos < extra.size();) {
        const size_t end = extra.find_first_of("\r\n", pos);
        std::string line = extra.substr(pos, end == std::string::npos ? end : end - pos);
        if (!line.empty()) native_headers.push_back(std::move(line));
        if (end == std::string::npos) break;
        pos = end + 1;
        if (extra[end] == '\r' && pos < extra.size() && extra[pos] == '\n') ++pos;
    }
    for (const std::string& line : native_headers) {
        curl_slist* next = curl_slist_append(headers, line.c_str());
        if (next) headers = next;
    }
    if (headers) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    if (get.lan_any_certificate && private_url(get.url)) {
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    }

    const CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (headers) curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    bool ok = result == CURLE_OK && !(get.quit && get.quit->load(std::memory_order_acquire));
    if (output && std::fclose(output) != 0) ok = false;
    if (!ok) {
        if (error && error->empty()) {
            *error = describe_curl_failure(result == CURLE_OK ? -1 : static_cast<int>(result),
                                           result == CURLE_OK ? std::string() : std::string(error_buf));
        }
        if (body) body->clear();
        if (output) { std::error_code ec; fs::remove(destination, ec); }
        return 0;
    }
    return static_cast<unsigned long>(status);
}

} // namespace server

void SongCache::start(LogFn log, const std::wstring& dir, int cache_mb, Fetch fetch)
{
    stop();
    log_ = log;
    dir_ = dir;
    cache_mb_ = cache_mb;
    fetch_ = std::move(fetch);
    {
        std::lock_guard<std::mutex> lock(mu_);
        quit_ = false;
        queue_.clear();
        loading_.clear();
        now_.clear();
        failed_.clear();
    }
    std::error_code ec;
    fs::create_directories(platform::path(dir_), ec);
    if (ec && log_) log_("custom-radio: couldn't create a server song cache: %s", ec.message().c_str());
    thread_ = std::thread([this] { loader(); });
}

void SongCache::stop()
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> lock(mu_);
    loading_.clear();
    queue_.clear();
}

std::wstring SongCache::base(const std::string& id) const
{
    std::string name = owns(id) ? id.substr(prefix_.size()) : std::string();
    for (char& c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' && c != '.') c = '_';
    if (name.empty()) name = "_";
    return platform::path_text(platform::path(dir_) / platform::path(platform::widen(name)));
}

void SongCache::prune() const
{
    struct File { fs::path path; std::uintmax_t size; fs::file_time_type used; };
    std::vector<File> files;
    std::uintmax_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(platform::path(dir_), ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec || !fs::is_regular_file(status)) { ec.clear(); continue; }
        if (it->path().extension() == ".download") continue;
        const std::uintmax_t size = it->file_size(ec);
        if (ec) { ec.clear(); continue; }
        const auto used = it->last_write_time(ec);
        if (ec) { ec.clear(); continue; }
        files.push_back({it->path(), size, used});
        total += size;
    }
    const std::uintmax_t limit = static_cast<std::uintmax_t>(std::max(256, cache_mb_)) << 20;
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used < b.used; });
    for (const File& file : files) {
        if (total <= limit) break;
        std::error_code remove_error;
        const std::uintmax_t size = fs::file_size(file.path, remove_error);
        if (!remove_error && fs::remove(file.path, remove_error) && !remove_error) total -= size;
    }
}

void SongCache::loader()
{
    for (;;) {
        std::string id;
        {
            std::unique_lock<std::mutex> lock(mu_);
            loading_.clear();
            cv_.wait(lock, [this] { return quit_ || !queue_.empty(); });
            if (quit_) return;
            id = queue_.front();
            queue_.pop_front();
            loading_ = id;
        }
        std::wstring have;
        if (cached(id, have)) continue;
        const std::wstring tmp_text = base(id) + L".download";
        const fs::path tmp = platform::path(tmp_text);
        std::string ext;
        try { ext = fetch_(id, tmp_text); } catch (...) { ext.clear(); }
        std::error_code ec;
        bool ok = ext.size() > 1 && ext.front() == '.' &&
                  std::all_of(ext.begin() + 1, ext.end(), [](unsigned char c) { return std::isalnum(c) != 0; }) &&
                  fs::is_regular_file(tmp, ec) && !ec && fs::file_size(tmp, ec) > 0 && !ec;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (quit_) ok = false;
        }
        const fs::path destination = platform::path(base(id) + server::widen(ext));
        if (ok) fs::rename(tmp, destination, ec);
        if (ok && ec) {
            ok = false;
            if (log_) log_("custom-radio: couldn't save a downloaded song in the cache: %s", ec.message().c_str());
        }
        if (ok) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                failed_.erase(id);
            }
            prune();
            continue;
        }
        ec.clear();
        fs::remove(tmp, ec);
        std::lock_guard<std::mutex> lock(mu_);
        if (!quit_) failed_.insert(id);
        loading_.clear();
    }
}

bool SongCache::cached(const std::string& id, std::wstring& path) const
{
    path.clear();
    if (!owns(id) || dir_.empty()) return false;
    const fs::path directory = platform::path(dir_);
    const std::string prefix = platform::narrow(platform::path_text(platform::path(base(id)).filename())) + ".";
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec || !fs::is_regular_file(status)) { ec.clear(); continue; }
        const std::string name = it->path().filename().string();
        if (name.rfind(prefix, 0) != 0 || (name.size() > 9 && name.compare(name.size() - 9, 9, ".download") == 0)) continue;
        if (it->file_size(ec) == 0 || ec) { ec.clear(); continue; }
        path = platform::path_text(it->path());
        // A cache hit is a use: the least recently used finished song is pruned first.
        fs::last_write_time(it->path(), fs::file_time_type::clock::now(), ec);
        return true;
    }
    return false;
}

bool SongCache::downloading(const std::string& id)
{
    std::lock_guard<std::mutex> lock(mu_);
    return loading_ == id || std::find(queue_.begin(), queue_.end(), id) != queue_.end();
}

bool SongCache::failed(const std::string& id)
{
    std::lock_guard<std::mutex> lock(mu_);
    return failed_.count(id) != 0;
}

void SongCache::prefetch(const std::vector<std::string>& ids)
{
    std::lock_guard<std::mutex> lock(mu_);
    if (quit_) return;
    std::deque<std::string> queue;
    if (!queue_.empty() && queue_.front() == now_) queue.push_back(now_);
    for (const auto& id : ids)
        if (owns(id) && !failed_.count(id) && id != loading_ && std::find(queue.begin(), queue.end(), id) == queue.end())
            queue.push_back(id);
    queue_.swap(queue);
    cv_.notify_all();
}

void SongCache::fetch_now(const std::string& id)
{
    std::lock_guard<std::mutex> lock(mu_);
    if (quit_ || !owns(id) || id == loading_) return;
    failed_.erase(id);
    queue_.erase(std::remove(queue_.begin(), queue_.end(), id), queue_.end());
    queue_.push_front(id);
    now_ = id;
    cv_.notify_all();
}

SongCache* server_songs(const std::string& id)
{
    for (SongCache* cache : {&plex_songs(), &subsonic_songs()})
        if (cache->owns(id)) return cache;
    return nullptr;
}

} // namespace fm
