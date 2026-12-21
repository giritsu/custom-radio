#pragma once
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fm::platform {
class MusicWatch {
public:
    using Files = std::vector<std::wstring>;
    ~MusicWatch();
    MusicWatch() = default;
    MusicWatch(const MusicWatch&) = delete;
    MusicWatch& operator=(const MusicWatch&) = delete;
    Files snapshot() const;
    bool start(std::wstring directory, std::function<void(Files)> changed);
    void stop();
    std::wstring error() const;
    static Files scan(const std::wstring& directory);
private:
    std::function<void(Files)> changed_;
    Files files_;
    std::thread worker_;
    std::atomic_bool stop_{false};
    std::condition_variable wake_;
    mutable std::mutex mutex_;
    std::wstring error_;
    void run(std::filesystem::path directory);
};
}
