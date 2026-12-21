// level.cpp  --  see level.hpp.
#include "level.hpp"
#include "loudness.hpp"
#include "tags.hpp"
#include "youtube.hpp"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace fm {
namespace {

std::string narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

// Size and last-write time of a file, so a measurement is redone when the file changes.
bool file_stamp(const std::wstring& path, unsigned long long* size, unsigned long long* mtime)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return false;
    *size = (unsigned long long)a.nFileSizeHigh << 32 | a.nFileSizeLow;
    *mtime = (unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
    return true;
}

struct Entry {
    double lufs = -200, peak = 0;
    unsigned long long size = 0, mtime = 0;
};

LogFn g_log = nullptr;
// Separate from the work/cache lock: publishing menu settings never waits for file I/O.
std::mutex g_cfg_mu;
std::condition_variable g_cfg_cv;
LevelConfig g_cfg;
std::wstring g_cache_path;
std::mutex g_mu;
std::condition_variable g_cv;
std::unordered_map<std::string, Entry> g_cache;
std::deque<std::string> g_first;        // measure these before anything else (the playing song)
std::deque<std::string> g_background;   // the rest
std::set<std::string> g_queued;         // in either queue
std::vector<std::string> g_waiting_yt;  // YouTube songs still downloading
std::set<std::string> g_failed;         // couldn't be read: don't try again this session
std::thread g_thread;
std::atomic<bool> g_stop{true};

bool is_file_key(const std::string& k) { return k.rfind("f:", 0) == 0; }
std::wstring key_path(const std::string& k) { return widen(k.substr(2)); }

// A cached measurement still valid for the file as it is now. Called with g_mu held.
const Entry* cached(const std::string& key)
{
    auto it = g_cache.find(key);
    if (it == g_cache.end()) return nullptr;
    if (is_file_key(key)) {
        unsigned long long size, mtime;
        if (!file_stamp(key_path(key), &size, &mtime) || size != it->second.size || mtime != it->second.mtime)
            return nullptr;
    }
    return &it->second;
}

void load_cache()
{
    FILE* f = _wfopen(g_cache_path.c_str(), L"rb");
    if (!f) return;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        // L <tab> lufs <tab> peak <tab> size <tab> mtime <tab> key
        if (line[0] != 'L' || line[1] != '\t') continue;
        char* p = line + 2;
        Entry e;
        char* end = nullptr;
        e.lufs = strtod(p, &end); if (*end != '\t') continue; p = end + 1;
        e.peak = strtod(p, &end); if (*end != '\t') continue; p = end + 1;
        e.size = strtoull(p, &end, 10); if (*end != '\t') continue; p = end + 1;
        e.mtime = strtoull(p, &end, 10); if (*end != '\t') continue; p = end + 1;
        std::string key(p);
        while (!key.empty() && (key.back() == '\n' || key.back() == '\r')) key.pop_back();
        if (!key.empty()) g_cache[key] = e;   // a later line for the same song wins
    }
    fclose(f);
}

void save_entry(const std::string& key, const Entry& e)
{
    if (FILE* f = _wfopen(g_cache_path.c_str(), L"ab")) {
        fprintf(f, "L\t%.2f\t%.4f\t%llu\t%llu\t%s\n", e.lufs, e.peak, e.size, e.mtime, key.c_str());
        fclose(f);
    }
}

float clamp_db(double db, const LevelConfig& cfg) { return (float)std::clamp(db, -24.0, (double)cfg.max_boost); }

void queue(const std::string& key, bool first)
{
    if (g_failed.count(key)) return;
    if (g_queued.count(key)) {
        if (!first) return;
        g_background.erase(std::remove(g_background.begin(), g_background.end(), key), g_background.end());
        g_first.erase(std::remove(g_first.begin(), g_first.end(), key), g_first.end());
    }
    g_queued.insert(key);
    (first ? g_first : g_background).push_back(key);
    g_cv.notify_one();
}

void worker(std::vector<std::wstring> files)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // MP4 files are decoded by Media Foundation (COM)
    struct ComDone { ~ComDone() { CoUninitialize(); } } com_done;
    level_add_files(files);

    size_t done = 0, failed = 0;
    unsigned long long started = 0, last_yt_check = 0;
    bool reported = true;
    while (!g_stop) {
        bool album;
        {
            std::unique_lock<std::mutex> lk(g_cfg_mu);
            g_cfg_cv.wait(lk, [] { return g_stop || g_cfg.on; });
            if (g_stop) break;
            album = g_cfg.album;
        }
        std::string key;
        bool first = false;
        {
            std::unique_lock<std::mutex> lk(g_mu);
            // YouTube songs that finished downloading join the background queue.
            const unsigned long long now = GetTickCount64();
            if (!g_waiting_yt.empty() && now - last_yt_check > 5000) {
                last_yt_check = now;
                std::vector<std::string> still;
                for (const std::string& k : g_waiting_yt) {
                    std::wstring path;
                    if (yt_cached(k.substr(3), path)) queue(k, false);
                    else still.push_back(k);
                }
                g_waiting_yt.swap(still);
            }
            if (g_first.empty() && g_background.empty()) {
                if (!reported && g_log) {
                    g_log("level: background measuring done: %zu songs in %.0f s%s", done,
                          (GetTickCount64() - started) / 1000.0, failed ? " (some couldn't be read)" : "");
                    reported = true;
                }
                g_cv.wait_for(lk, std::chrono::seconds(5), [] {
                    return g_stop || !g_first.empty() || !g_background.empty();
                });
                continue;
            }
            first = !g_first.empty();
            key = first ? g_first.front() : g_background.front();
            (first ? g_first : g_background).pop_front();
            g_queued.erase(key);
            if (cached(key)) continue;
        }
        if (!first && is_file_key(key)) {
            TrackTags t;
            if (FILE* fp = _wfopen(key_path(key).c_str(), L"rb")) { read_tags(fp, t); fclose(fp); }
            if (!std::isnan(t.rg_track) || (album && !std::isnan(t.rg_album))) continue;
        }
        if (!first && reported) { reported = false; started = GetTickCount64(); done = 0; failed = 0; }
        // YouTube: only a downloaded song can be measured.
        if (key.rfind("yt:", 0) == 0) {
            std::wstring path;
            if (!yt_cached(key.substr(3), path)) {
                std::lock_guard<std::mutex> lk(g_mu);
                if (std::find(g_waiting_yt.begin(), g_waiting_yt.end(), key) == g_waiting_yt.end())
                    g_waiting_yt.push_back(key);
                continue;
            }
        }
        double lufs = -200, peak = 0;
        const unsigned long long t0 = GetTickCount64();
        if (!level_measure_song(key, &lufs, &peak, g_stop)) {
            if (g_stop) break;
            std::lock_guard<std::mutex> lk(g_mu);
            g_failed.insert(key);
            ++failed;
            continue;
        }
        Entry e;
        e.lufs = lufs;
        e.peak = peak;
        if (is_file_key(key)) file_stamp(key_path(key), &e.size, &e.mtime);
        {
            std::lock_guard<std::mutex> lk(g_mu);
            g_cache[key] = e;
        }
        save_entry(key, e);
        ++done;
        if (first && g_log)
            g_log("level: measured the playing song: %.1f LUFS (%.1f s to measure)", lufs, (GetTickCount64() - t0) / 1000.0);
        Sleep(first ? 0 : 20);   // leave the game the CPU between background songs
    }
}

} // namespace

std::string level_key_file(const std::wstring& path) { return "f:" + narrow(path); }
std::string level_key_youtube(const std::string& id) { return "yt:" + id; }

void level_configure(const LevelConfig& cfg)
{
    {
        std::lock_guard<std::mutex> lk(g_cfg_mu);
        g_cfg = cfg;
    }
    g_cfg_cv.notify_one();
}

LevelConfig level_track_config()
{
    std::lock_guard<std::mutex> lk(g_cfg_mu);
    auto cfg = g_cfg;
    if (g_stop) cfg.on = false;
    return cfg;
}

void level_start(LogFn log, const std::wstring& data_dir, const LevelConfig& cfg, std::vector<std::wstring> files)
{
    g_log = log;
    g_cache_path = data_dir + L"\\loudness.txt";
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_cache.clear(); g_first.clear(); g_background.clear(); g_queued.clear();
        g_waiting_yt.clear(); g_failed.clear();
        load_cache();
    }
    level_configure(cfg);
    g_stop = false;
    if (log && cfg.on)
        log("level: songs evened out to %.0f LUFS (%s gain first, at most +%.0f dB)", cfg.target,
            cfg.album ? "album" : "track", cfg.max_boost);
    else if (log)
        log("level: off (level_songs=0): songs play at their own loudness");
    g_thread = std::thread(worker, std::move(files));
}

void level_add_files(const std::vector<std::wstring>& files)
{
    for (const std::wstring& f : files) {
        if (g_stop) return;
        const auto key = level_key_file(f);
        std::lock_guard<std::mutex> lk(g_mu);
        queue(key, false);
    }
}

void level_stop()
{
    {
        std::scoped_lock lk(g_cfg_mu, g_mu);
        g_stop = true;
    }
    g_cfg_cv.notify_all();
    g_cv.notify_all();
    if (g_thread.joinable()) g_thread.join();
}

bool level_gain(const LevelConfig& cfg, const std::string& key, const TrackTags* tags, float* db, std::string* why)
{
    if (!cfg.on || g_stop) return false;
    char buf[96];
    if (tags) {
        const bool album = cfg.album && !std::isnan(tags->rg_album);
        const float rg = album ? tags->rg_album : tags->rg_track;
        if (!std::isnan(rg)) {
            *db = clamp_db(rg + (cfg.target - kReplayGainRef), cfg);
            snprintf(buf, sizeof buf, "ReplayGain %s tag %+.1f dB", album ? "album" : "track", rg);
            *why = buf;
            return true;
        }
    }
    std::lock_guard<std::mutex> lk(g_mu);
    if (const Entry* e = cached(key)) {
        *db = e->lufs <= -70 ? 0.0f : clamp_db(cfg.target - e->lufs, cfg);
        snprintf(buf, sizeof buf, "measured %.1f LUFS", e->lufs);
        *why = buf;
        return true;
    }
    queue(key, true);
    *why = "not measured yet (measuring it now)";
    return false;
}

void level_note_youtube(const std::vector<std::string>& ids)
{
    if (g_stop) return;
    std::lock_guard<std::mutex> lk(g_mu);
    for (const std::string& id : ids) {
        const std::string key = level_key_youtube(id);
        if (!cached(key)) queue(key, false);
    }
}

} // namespace fm
