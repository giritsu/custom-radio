#include "music_watch.hpp"
#include "base.hpp"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <system_error>
#include <sys/inotify.h>
#include <unordered_map>
#include <unistd.h>

namespace fm::platform {
namespace {
bool playable(const std::filesystem::path& file)
{
    auto extension = file.extension().generic_u8string();
    for (auto& value : extension) value = static_cast<unsigned char>(std::tolower(value));
    static constexpr std::string_view extensions[] = {
        ".mp3", ".flac", ".wav", ".ogg", ".mp4", ".m4a", ".aac", ".wma"
    };
    const auto value = reinterpret_cast<const char*>(extension.data());
    return extension.size() > 1 && std::find(std::begin(extensions), std::end(extensions),
        std::string_view(value, extension.size())) != std::end(extensions);
}
}

std::vector<std::wstring> MusicWatch::scan(const std::wstring& directory)
{
    Files result;
    const auto root = path(directory);
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(root,
        std::filesystem::directory_options::follow_directory_symlink, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto& entry = *it;
        std::error_code typeError;
        const bool directoryEntry = entry.is_directory(typeError);
        if (typeError) continue;
        if (it.depth() >= 8) it.disable_recursion_pending();
        if (directoryEntry || result.size() >= 100000) continue;
        std::error_code regularError;
        if (entry.is_regular_file(regularError) && !regularError && playable(entry.path()))
            result.push_back(path_text(entry.path()));
    }
    return result;
}

MusicWatch::~MusicWatch() { stop(); }

MusicWatch::Files MusicWatch::snapshot() const
{
    std::lock_guard lock(mutex_);
    return files_;
}

bool MusicWatch::start(std::wstring directory, std::function<void(Files)> changed)
{
    if (worker_.joinable() || !changed) return false;
    stop_.store(false, std::memory_order_relaxed);
    changed_ = std::move(changed);
    error_.clear();
    worker_ = std::thread([this, directory = path(directory)] { run(directory); });
    return true;
}

void MusicWatch::stop()
{
    stop_.store(true, std::memory_order_relaxed);
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void MusicWatch::run(std::filesystem::path directory)
{
    int descriptor = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    std::unordered_map<int, std::filesystem::path> watchNames;
    bool pollingFallback = descriptor < 0;
    auto fail = [this](const char* message) {
        std::lock_guard lock(mutex_);
        if (error_.empty()) error_ = widen(message);
    };
    auto addTree = [&, this](const std::filesystem::path& root) {
        auto add = [&](const std::filesystem::path& watched) {
            if (std::find_if(watchNames.begin(), watchNames.end(), [&](const auto& entry) {
                return entry.second == watched;
            }) != watchNames.end()) return;
            const auto wd = inotify_add_watch(descriptor, watched.c_str(),
                IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MOVED_FROM | IN_MOVED_TO |
                IN_CLOSE_WRITE | IN_MODIFY | IN_MOVE_SELF | IN_ATTRIB);
            if (wd < 0) { pollingFallback = true; return; }
            watchNames.insert_or_assign(wd, watched);
        };
        add(root);
        std::error_code ec;
        std::filesystem::recursive_directory_iterator it(root,
            std::filesystem::directory_options::follow_directory_symlink, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            if (it.depth() >= 8) it.disable_recursion_pending();
            std::error_code typeError;
            if (!it->is_directory(typeError) || typeError) continue;
            const auto key = it->path();
            if (std::find_if(watchNames.begin(), watchNames.end(), [&](const auto& value) {
                return value.second == key;
            }) != watchNames.end()) continue;
            add(key);
        }
    };
    if (!pollingFallback) addTree(directory);
    Files known = scan(path_text(directory));
    {
        std::lock_guard lock(mutex_);
        files_ = known;
    }
    changed_(known);
    std::unique_lock lock(mutex_);
    bool dirty = pollingFallback;
    uint64_t changedAt = 0;
    uint64_t lastPollScan = ticks();
    for (;;) {
        if (stop_.load(std::memory_order_relaxed)) break;
        lock.unlock();
        pollfd io{descriptor, POLLIN, 0};
        // Initially poll immediately, then allow two quiet seconds. Native
        // writers producing directory events keep extending that quiet period.
        if (!dirty && !pollingFallback && descriptor >= 0 && poll(&io, 1, 2000) < 0 && errno != EINTR) {
            fail("Music folder watch failed");
            pollingFallback = true;
        }
        if (descriptor >= 0) {
            alignas(inotify_event) char data[65536];
            for (;;) {
                const auto length = read(descriptor, data, sizeof data);
                if (length < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
                if (length <= 0) break;
                for (size_t offset = 0; offset + sizeof(inotify_event) <= static_cast<size_t>(length);) {
                    const auto& event = *reinterpret_cast<const inotify_event*>(data + offset);
                    if (event.mask & IN_Q_OVERFLOW) {
                        pollingFallback = true;
                        dirty = true;
                        changedAt = ticks();
                        offset += sizeof(inotify_event) + event.len;
                        continue;
                    }
                    if (event.mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) {
                        watchNames.erase(event.wd);
                        if (!pollingFallback) addTree(directory);
                    } else if (const auto parent = watchNames.find(event.wd);
                               parent != watchNames.end() && event.len && event.name[0]) {
                        std::error_code ec;
                        if (std::filesystem::is_directory(parent->second / event.name, ec) && !ec) {
                            const auto relative = parent->second / event.name;
                            addTree(relative);
                        }
                    }
                    dirty = true;
                    changedAt = ticks();
                    offset += sizeof(inotify_event) + event.len;
                }
            }
        }
        if (stop_.load(std::memory_order_relaxed)) break;
        auto now = ticks();
        const bool pollDue = pollingFallback && now >= lastPollScan + 2000;
        if ((dirty && (!changedAt || now >= changedAt + 2000)) || pollDue) {
            auto next = scan(path_text(directory));
            if (next != known) {
                known = std::move(next);
                {
                    std::lock_guard guard(mutex_);
                    files_ = known;
                }
                changed_(known);
            }
            dirty = false;
            changedAt = 0;
            lastPollScan = now;
        }
        lock.lock();
        wake_.wait_for(lock, std::chrono::milliseconds((dirty || pollingFallback) ? 2000 : 250), [this] {
            return stop_.load(std::memory_order_relaxed);
        });
    }
    if (descriptor >= 0) close(descriptor);
}

} // namespace fm::platform
