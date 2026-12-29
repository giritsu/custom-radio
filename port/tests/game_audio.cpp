#include "game_audio.hpp"
#include "station_table.inc"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

using namespace fm;

namespace {

constexpr std::uintptr_t kEnqueueSlotRva = 0x6794158;
constexpr std::uintptr_t kDequeueSlotRva = 0x6794148;
constexpr std::size_t kMappingSize = 0x6795000 + 0x1000;
constexpr std::uint32_t kProcess = 3;
constexpr std::uint32_t kFrames = 960;
constexpr std::size_t kOutLen = kFrames * 2 * sizeof(float);

struct FakeId {
    std::uint32_t kind, stream, sequence;
};

struct __attribute__((packed)) ApuResultShape {
    std::uint32_t kind, stream, sequence, options;
    std::uint64_t context;
    std::uint32_t state;
    std::uint64_t state_data;
    std::uint64_t usec;
    std::int32_t error;
    std::uint32_t frames;
    std::uint32_t output_length;
    std::uint64_t output;
    float pitch;
    std::uint32_t input_length;
    std::uint64_t input;
};
static_assert(sizeof(ApuResultShape) == 0x50, "ApuResult shape");

using EnqueueFn = std::int32_t (__attribute__((ms_abi)) *)(void*, const std::uint8_t*, std::uint32_t*);
using DequeueFn = std::int32_t (__attribute__((ms_abi)) *)(void*, std::uint8_t*);

std::deque<FakeId> g_results;
int g_enqueued = 0;
int g_dequeued = 0;

extern "C" __attribute__((ms_abi)) std::int32_t fake_enqueue(
    void*, const std::uint8_t* command, std::uint32_t* total)
{
    ++g_enqueued;
    if (total) *total = static_cast<std::uint32_t>(g_enqueued);
    FakeId id{};
    std::memcpy(&id.kind, command, 4);
    std::memcpy(&id.stream, command + 4, 4);
    std::memcpy(&id.sequence, command + 8, 4);
    g_results.push_back(id);
    return 0;
}

extern "C" __attribute__((ms_abi)) std::int32_t fake_dequeue(
    void*, std::uint8_t* result)
{
    ++g_dequeued;
    if (!result || g_results.empty()) return 0x8AC81001;
    const FakeId id = g_results.front();
    g_results.pop_front();
    ApuResultShape answer{};
    answer.kind = id.kind;
    answer.stream = id.stream;
    answer.sequence = id.sequence;
    std::memcpy(result, &answer, sizeof answer);
    return 0;
}

void test_log(const char* fmt, ...) { (void)fmt; }

void check(bool good, const char* message)
{
    if (!good) {
        std::fprintf(stderr, "native game-audio hook: %s\n", message);
        std::exit(1);
    }
}

void put32(std::uint8_t* command, std::size_t offset, std::uint32_t value)
{
    std::memcpy(command + offset, &value, sizeof value);
}

void put64(std::uint8_t* command, std::size_t offset, std::uint64_t value)
{
    std::memcpy(command + offset, &value, sizeof value);
}

std::uint32_t crc32(const std::vector<std::uint8_t>& data)
{
    std::uint32_t table[256];
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int bit = 0; bit < 8; ++bit) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::uint8_t byte : data) c = table[(c ^ byte) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

std::uint64_t fingerprint(const std::vector<std::uint8_t>& first,
                          const std::vector<std::uint8_t>& second)
{
    return static_cast<std::uint64_t>(crc32(first)) << 32 | crc32(second);
}

void write_index(const std::filesystem::path& path, std::uint64_t key, std::uint32_t item)
{
    std::ofstream out(path, std::ios::binary);
    check(static_cast<bool>(out), "temp index file opens");
    const char magic[8] = {'L', 'S', 'I', 'X', 1, 0, 0, 0};
    out.write(magic, sizeof magic);
    const std::uint32_t count = 1;
    out.write(reinterpret_cast<const char*>(&count), sizeof count);
    out.write(reinterpret_cast<const char*>(&key), sizeof key);
    out.write(reinterpret_cast<const char*>(&item), sizeof item);
    out.flush();
    check(static_cast<bool>(out), "temp index file writes");
}

void make_command(std::uint8_t* command, std::uint32_t stream, std::uint32_t sequence,
                  const std::vector<std::uint8_t>& packet, std::vector<float>& output)
{
    std::memset(command, 0, 64);
    put32(command, 0, kProcess);
    put32(command, 4, stream);
    put32(command, 8, sequence);
    put32(command, 36, kFrames);
    put32(command, 40, static_cast<std::uint32_t>(packet.size()));
    put64(command, 44, reinterpret_cast<std::uint64_t>(packet.data()));
    put32(command, 52, static_cast<std::uint32_t>(kOutLen));
    put64(command, 56, reinterpret_cast<std::uint64_t>(output.data()));
}

bool unchanged(const std::vector<float>& output, float sentinel)
{
    for (float sample : output)
        if (sample != sentinel) return false;
    return true;
}

} // namespace

int main()
{
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() /
        ("custom-radio-game-audio-" + std::to_string(getpid()));
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    check(!ec, "temp folder created");
    const std::filesystem::path index_path = folder / "custom-index.lsix";

    std::size_t catalog_index = 0;
    bool found_item = false;
    for (std::size_t i = 0; i < sizeof(kCatalog) / sizeof(kCatalog[0]); ++i) {
        if (kCatalog[i].station == 1 && std::strcmp(kCatalog[i].role, "music") == 0) {
            catalog_index = i;
            found_item = true;
            break;
        }
    }
    check(found_item, "catalog has a Back Country music item");

    const std::vector<std::uint8_t> first_packet(32, 0x11);
    const std::vector<std::uint8_t> second_packet(32, 0x22);
    const std::vector<std::uint8_t> other_first(32, 0x33);
    const std::vector<std::uint8_t> other_second(32, 0x45);
    const std::uint64_t key = fingerprint(first_packet, second_packet);
    check(key != fingerprint(other_first, other_second), "fingerprints differ");
    const std::uint32_t item = static_cast<std::uint32_t>(catalog_index + 1);
    write_index(index_path, key, item);

    void* mapping = mmap(nullptr, kMappingSize, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(mapping != MAP_FAILED, "fake game mapping allocated");
    const std::uint64_t base = reinterpret_cast<std::uint64_t>(mapping);
    const std::uint64_t fake_enqueue_addr = reinterpret_cast<std::uint64_t>(&fake_enqueue);
    const std::uint64_t fake_dequeue_addr = reinterpret_cast<std::uint64_t>(&fake_dequeue);
    std::memcpy(reinterpret_cast<void*>(base + kEnqueueSlotRva),
                &fake_enqueue_addr, sizeof fake_enqueue_addr);
    std::memcpy(reinterpret_cast<void*>(base + kDequeueSlotRva),
                &fake_dequeue_addr, sizeof fake_dequeue_addr);

    check(!game_audio_installed(), "hook starts uninstalled");
    check(game_audio_install(&test_log, index_path.wstring(), base), "game-audio hook installs");
    check(game_audio_installed(), "hook reports installed");

    std::uint64_t patched_enqueue_addr = 0, patched_dequeue_addr = 0;
    std::memcpy(&patched_enqueue_addr, reinterpret_cast<void*>(base + kEnqueueSlotRva),
                sizeof patched_enqueue_addr);
    std::memcpy(&patched_dequeue_addr, reinterpret_cast<void*>(base + kDequeueSlotRva),
                sizeof patched_dequeue_addr);
    check(patched_enqueue_addr != 0 && patched_enqueue_addr != fake_enqueue_addr,
          "enqueue slot patched");
    check(patched_dequeue_addr != 0 && patched_dequeue_addr != fake_dequeue_addr,
          "dequeue slot patched");
    const EnqueueFn enqueue_hook = reinterpret_cast<EnqueueFn>(patched_enqueue_addr);
    const DequeueFn dequeue_hook = reinterpret_cast<DequeueFn>(patched_dequeue_addr);

    game_feed_set_boost_db(0.0f);
    game_audio_set_lengths(kCatalog[catalog_index].seconds, nullptr, 0);
    game_audio_set_custom_playing(true);
    const std::vector<std::int16_t> pcm(48000 * 2, 16384);
    game_feed_push(pcm.data(), 48000, 48000, 1.0f);

    constexpr float kSentinel = 0.25f;
    std::vector<float> out_a1(kFrames * 2, kSentinel);
    std::vector<float> out_a2(kFrames * 2, kSentinel);
    std::vector<float> out_b1(kFrames * 2, kSentinel);
    std::vector<float> out_b2(kFrames * 2, kSentinel);
    std::uint8_t command_a1[64]{}, command_a2[64]{}, command_b1[64]{}, command_b2[64]{};
    make_command(command_a1, 1, 1, first_packet, out_a1);
    make_command(command_a2, 1, 2, second_packet, out_a2);
    make_command(command_b1, 2, 1, other_first, out_b1);
    make_command(command_b2, 2, 2, other_second, out_b2);
    void* const handle_a = reinterpret_cast<void*>(0x12340000);
    void* const handle_b = reinterpret_cast<void*>(0x12350000);
    std::uint32_t total = 0;
    check(enqueue_hook(handle_a, command_a1, &total) == 0, "matching stream command 1 forwarded");
    check(enqueue_hook(handle_a, command_a2, &total) == 0, "matching stream command 2 forwarded");
    check(enqueue_hook(handle_b, command_b1, &total) == 0, "other stream command 1 forwarded");
    check(enqueue_hook(handle_b, command_b2, &total) == 0, "other stream command 2 forwarded");

    std::uint8_t result[0x50]{};
    check(dequeue_hook(handle_a, result) == 0, "dequeue 1 forwarded");
    check(dequeue_hook(handle_a, result) == 0, "dequeue 2 forwarded");
    check(dequeue_hook(handle_b, result) == 0, "dequeue 3 forwarded");
    check(dequeue_hook(handle_b, result) == 0, "dequeue 4 forwarded");
    check(g_enqueued == 4 && g_dequeued == 4, "patched slots call the wrappers");

    bool music = true;
    for (float sample : out_a2)
        if (std::fabs(sample - 0.5f) > 0.02f) music = false;
    check(music, "Custom output contains the pushed music");
    check(unchanged(out_a1, kSentinel), "first unmatched packet stays untouched");
    check(unchanged(out_b1, kSentinel) && unchanged(out_b2, kSentinel),
          "non-matching stream retains sentinel PCM");
    long long replaced = 0, missed = 0;
    game_audio_stats(&replaced, &missed);
    check(replaced == 1 && missed == 0, "stats report one replaced packet");

    unsigned parked_depth = 0;
    check(game_feed_begin_parked(&parked_depth) && parked_depth > 0, "parked speaker takes the ring cursor");
    std::vector<float> parked_pcm(2048 * 2, 0.0f);
    const size_t parked_frames = game_feed_read_parked(parked_pcm.data(), 2048);
    check(parked_frames > 0, "parked speaker reads buffered music");
    bool parked_sound = false;
    for (size_t i = 0; i < parked_frames * 2; ++i)
        if (std::fabs(parked_pcm[i]) > 0.01f) parked_sound = true;
    check(parked_sound, "parked speech output is not silence");
    game_feed_end_parked(true);

    game_audio_uninstall();
    check(!game_audio_installed(), "uninstall clears installed state");
    std::uint64_t restored_enqueue = 0, restored_dequeue = 0;
    std::memcpy(&restored_enqueue, reinterpret_cast<void*>(base + kEnqueueSlotRva),
                sizeof restored_enqueue);
    std::memcpy(&restored_dequeue, reinterpret_cast<void*>(base + kDequeueSlotRva),
                sizeof restored_dequeue);
    check(restored_enqueue == fake_enqueue_addr, "enqueue slot restored");
    check(restored_dequeue == fake_dequeue_addr, "dequeue slot restored");
    check(game_feed_depth() == -1 && !game_audio_custom_heard(1000),
          "uninstall clears stream and activity state");

    munmap(mapping, kMappingSize);
    std::filesystem::remove_all(folder, ec);
    std::puts("native game-audio hook: passed");
    return 0;
}
