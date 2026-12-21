// Synced lyrics from LRCLIB, cached below the caller's native data directory.
#include "lyrics.hpp"
#include "json_lite.hpp"
#include "platform/base.hpp"
#include "platform/http.hpp"
#include "platform/media_lrc.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fm {
namespace {

std::string url_encode(const std::string& value)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') out.push_back(static_cast<char>(c));
        else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

std::string hash_hex(const std::string& value)
{
    uint64_t hash = 1469598103934665603ull;
    for (unsigned char c : value) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    char buffer[17];
    std::snprintf(buffer, sizeof buffer, "%016llX", static_cast<unsigned long long>(hash));
    return buffer;
}

std::string make_key(const std::string& title, const std::string& artist, double length)
{
    std::string key = title;
    key += '\x1f';
    key += artist;
    key += '\x1f';
    if (length > 0) key += std::to_string(static_cast<int>(std::llround(length)));
    return key;
}

bool http_get(const std::string& url, std::string& body, uint32_t& status, LogFn log)
{
    body.clear();
    platform::HttpConn connection;
    status = connection.open(platform::widen(url), log);
    if (status != 200) return status == 404;
    char buffer[32768];
    for (;;) {
        const size_t got = connection.read(buffer, std::min(sizeof buffer, (4u << 20) + 1 - body.size()));
        if (!got) break;
        body.append(buffer, got);
        if (body.size() > (4u << 20)) { body.clear(); return false; }
    }
    return true;
}

} // namespace

void Lyrics::start(LogFn log, const std::wstring& data_dir)
{
    stop();
    log_ = log;
    dir_ = data_dir;
    quit_ = false;
    thread_ = std::thread([this] { worker(); });
}

void Lyrics::stop()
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
    lines_.reset();
    lines_key_.clear();
    mem_.clear();
    retry_at_.clear();
}

bool Lyrics::fetch(const Request& request, std::string& lrc, bool& found)
{
    found = false;
    auto instrumental = [](const json::Json& item) {
        const json::Json* value = item.get("instrumental");
        return value && value->kind == json::Json::Bool && value->num != 0;
    };
    // 1 = found, 0 = a valid response with no synced lyrics, -1 = transport/parse failure.
    auto query = [&](const std::string& url, bool search) -> int {
        std::string body;
        uint32_t status = 0;
        if (!http_get(url, body, status, log_)) return -1;
        if (status == 404) return 0;
        if (status != 200) return -1;
        json::Json root;
        json::JsonParser parser{body.data(), body.data() + body.size()};
        if (!parser.value(root)) return -1;
        if (search) {
            if (root.kind != json::Json::Arr) return 0;
            const json::Json* best = nullptr;
            double best_delta = 1e9;
            for (const auto& item : root.arr) {
                const std::string synced = item.s("syncedLyrics");
                if (synced.empty() || instrumental(item)) continue;
                double delta = 0;
                if (request.len > 0) {
                    delta = std::fabs(item.n("duration") - request.len);
                    if (delta > 15.0) continue;
                }
                if (!best || delta < best_delta) { best = &item; best_delta = delta; }
            }
            if (!best) return 0;
            lrc = best->s("syncedLyrics");
            found = !lrc.empty();
            return found ? 1 : 0;
        }
        lrc = root.s("syncedLyrics");
        found = !lrc.empty();
        return found ? 1 : 0;
    };

    int result = -1;
    if (!request.artist.empty()) {
        std::string url = "https://lrclib.net/api/get?artist_name=" + url_encode(request.artist) +
                          "&track_name=" + url_encode(request.title);
        if (request.len > 0) url += "&duration=" + std::to_string(static_cast<int>(std::llround(request.len)));
        result = query(url, false);
    }
    if (result <= 0) {
        std::string url = "https://lrclib.net/api/search?";
        if (!request.artist.empty()) url += "artist_name=" + url_encode(request.artist) + "&track_name=" + url_encode(request.title);
        else url += "q=" + url_encode(request.title);
        const int searched = query(url, true);
        if (searched >= 0) result = searched;
    }
    return result >= 0;
}

bool Lyrics::load(const Request& request, std::shared_ptr<const std::vector<LyricLine>>& out)
{
    out.reset();
    if (dir_.empty()) return false;
    const std::filesystem::path dir = platform::path(dir_) / "lyrics";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) return false;
    const std::filesystem::path file = dir / (hash_hex(request.key) + ".lrc");
    std::string lrc;
    if (std::filesystem::is_regular_file(file, ec)) {
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        const std::streamoff size = in ? static_cast<std::streamoff>(in.tellg()) : std::streamoff(-1);
        if (size >= 0 && size < (8 << 20)) {
            lrc.resize(static_cast<size_t>(size));
            in.seekg(0);
            if (size) in.read(lrc.data(), size);
            if (!in && size) return false;
        } else if (size != 0) return false;
        out = std::make_shared<const std::vector<LyricLine>>(platform::parse_lrc(lrc));
        return true;
    }

    bool found = false;
    if (!fetch(request, lrc, found)) {
        if (log_) log_("lyrics: request failed for %s - %s (will retry)", request.artist.c_str(), request.title.c_str());
        return false;
    }
    const auto parsed = platform::parse_lrc(found ? lrc : std::string());
    if (log_) {
        if (!found) log_("lyrics: no synced lyrics for %s - %s", request.artist.c_str(), request.title.c_str());
        else log_("lyrics: %zu line(s) for %s - %s", parsed.size(), request.artist.c_str(), request.title.c_str());
    }
    std::filesystem::path temporary = file;
    temporary += ".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (output && found) output.write(lrc.data(), static_cast<std::streamsize>(lrc.size()));
        output.close();
        if (output) std::filesystem::rename(temporary, file, ec);
    }
    out = std::make_shared<const std::vector<LyricLine>>(parsed);
    return true;
}

void Lyrics::worker()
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
        std::shared_ptr<const std::vector<LyricLine>> lines;
        bool ok = true;
        if (auto it = mem_.find(request.key); it != mem_.end()) lines = it->second;
        else {
            ok = load(request, lines);
            if (ok) {
                mem_[request.key] = lines;
                if (mem_.size() > 8) mem_.clear();
            }
        }
        {
            std::lock_guard lock(mu_);
            in_flight_ = false;
            if (ok) {
                if (want_key_ == request.key) {
                    lines_ = lines;
                    lines_key_ = request.key;
                }
                retry_at_.erase(request.key);
            } else retry_at_[request.key] = platform::ticks() + 30000;
        }
    }
}

std::string Lyrics::tick(const std::string& title, const std::string& artist, double len_s, double pos_s)
{
    if (title.empty()) return {};
    const std::string key = make_key(title, artist, len_s);
    const uint64_t now = platform::ticks();
    std::shared_ptr<const std::vector<LyricLine>> lines;
    {
        std::lock_guard lock(mu_);
        if (key != want_key_) {
            want_key_ = key;
            want_ = {key, title, artist, len_s};
            lines_.reset();
            lines_key_.clear();
            pending_ = true;
            cv_.notify_one();
        } else if (lines_key_ != key && !pending_ && !in_flight_) {
            const auto retry = retry_at_.find(key);
            if (retry == retry_at_.end() || now >= retry->second) {
                pending_ = true;
                cv_.notify_one();
            }
        }
        if (lines_key_ == key && lines_) lines = lines_;
    }
    if (!lines) return {};
    const auto& values = *lines;
    const auto it = std::upper_bound(values.begin(), values.end(), pos_s,
        [](double position, const LyricLine& line) { return position < line.t; });
    return it == values.begin() ? std::string() : std::prev(it)->text;
}

} // namespace fm
