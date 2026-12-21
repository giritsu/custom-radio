#pragma once
// Byte-for-byte compatible with the Wine/Linux bridge. Native builds talk to MPRIS directly, but
// keep this mapping available for a separately installed bridge and for interoperability tests.
// control.bin contains BridgeControl; sound.bin contains BridgeSound and a 48 kHz stereo float ring.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fm {

constexpr uint32_t kBridgeMagic = 0x31425053;       // "SPB1"
constexpr uint32_t kBridgeFrames = 1u << 16;        // 1.36 s at 48 kHz
constexpr uint32_t kBridgeStaleMs = 2000;

struct BridgeControl {
    uint32_t magic;
    volatile uint32_t session;
    volatile uint32_t game_beat;
    volatile uint32_t activation;
    volatile uint32_t want_play;
    volatile int32_t seek_total_ms;
    volatile float volume;
    volatile uint32_t cmd_w;
    volatile uint32_t cmds[16];
    volatile uint32_t closing;
    uint32_t spare_game[7];
    volatile uint32_t bridge_beat;
    volatile uint32_t state_seq;
    uint32_t found, playing;
    uint32_t song_id;
    uint32_t spare_song;
    double pos_s, len_s;
    char title[256], artist[256];
    volatile uint32_t repeating;
    uint32_t spare_bridge;
};
static_assert(offsetof(BridgeControl, cmds) == 32 && offsetof(BridgeControl, closing) == 96);
static_assert(offsetof(BridgeControl, bridge_beat) == 128 && offsetof(BridgeControl, song_id) == 144);
static_assert(offsetof(BridgeControl, pos_s) == 152 && offsetof(BridgeControl, title) == 168);
static_assert(offsetof(BridgeControl, repeating) == 680 && sizeof(BridgeControl) == 688);

struct BridgeSound {
    uint32_t magic, frames;
    volatile uint64_t written;
    volatile uint32_t beat;
    uint32_t spare[11];
    float ring[kBridgeFrames * 2];
};
static_assert(offsetof(BridgeSound, written) == 8 && offsetof(BridgeSound, ring) == 64);
static_assert(sizeof(BridgeSound) == 64 + kBridgeFrames * 2 * sizeof(float));
static_assert(std::endian::native == std::endian::little && std::numeric_limits<float>::is_iec559);

// Native Linux is not Wine. Kept as part of the original public seam so callers need no platform branch.
inline bool under_wine() { return false; }

inline uint32_t bridge_load(const volatile uint32_t& value)
{
    return __atomic_load_n(&value, __ATOMIC_ACQUIRE);
}
inline uint64_t bridge_load(const volatile uint64_t& value)
{
    return __atomic_load_n(&value, __ATOMIC_ACQUIRE);
}
inline void bridge_store(volatile uint32_t& target, uint32_t value)
{
    __atomic_store_n(&target, value, __ATOMIC_RELEASE);
}
inline void bridge_store(volatile uint64_t& target, uint64_t value)
{
    __atomic_store_n(&target, value, __ATOMIC_RELEASE);
}

// The default directory belongs to the loaded native module, never to game data. The path overload
// is useful to embedders that install their bridge at a different known resource location.
class BridgeFile {
public:
    BridgeFile() = default;
    BridgeFile(const BridgeFile&) = delete;
    BridgeFile& operator=(const BridgeFile&) = delete;
    ~BridgeFile() { close(); }

    void* open(const wchar_t* name, uint32_t size)
    {
        if (!name) return nullptr;
        std::string utf8;
        // Module resource filenames are ASCII in the bridge protocol. Reject rather than silently
        // changing the meaning of a non-ASCII locale-dependent filename.
        for (const wchar_t* p = name; *p; ++p) {
            if (*p < 0 || *p > 0x7f) return nullptr;
            utf8.push_back(static_cast<char>(*p));
        }
        Dl_info info{};
        if (!dladdr(reinterpret_cast<void*>(&under_wine), &info) || !info.dli_fname) return nullptr;
        const std::filesystem::path dir = std::filesystem::absolute(info.dli_fname).parent_path() / "linux-bridge";
        return open(dir / utf8, size);
    }

    void* open(const std::filesystem::path& file, size_t size)
    {
        close();
        if (!size || size > static_cast<size_t>(std::numeric_limits<off_t>::max())) return nullptr;
        std::error_code ec;
        if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
        if (ec) return nullptr;
        fd_ = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd_ < 0) return nullptr;
        struct stat st {};
        if (fstat(fd_, &st) != 0 || !S_ISREG(st.st_mode) || ftruncate(fd_, static_cast<off_t>(size)) != 0) {
            close();
            return nullptr;
        }
        view_ = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (view_ == MAP_FAILED) {
            view_ = nullptr;
            close();
            return nullptr;
        }
        size_ = size;
        path_ = file;
        return view_;
    }

    void close()
    {
        if (view_) munmap(view_, size_);
        if (fd_ >= 0) ::close(fd_);
        view_ = nullptr;
        fd_ = -1;
        size_ = 0;
        path_.clear();
    }

    void* data() const { return view_; }
    size_t size() const { return size_; }
    bool valid() const { return view_ != nullptr; }
    const std::filesystem::path& path() const { return path_; }

private:
    int fd_ = -1;
    void* view_ = nullptr;
    size_t size_ = 0;
    std::filesystem::path path_;
};

} // namespace fm
