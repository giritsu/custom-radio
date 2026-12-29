// game_audio.cpp  --  see game_audio.hpp.
#include "game_audio.hpp"
#include "base.hpp"
#include "beat_track.hpp"
#include "song_part.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fm {
namespace {

#include "station_table.inc"   // generated from the research catalog: audio.rpf offset -> station, song, length

// GTA VI 1.0.2.1: where xapu.dll!XApuEnqueueCommand's address is kept in the game's import table.
constexpr uintptr_t kEnqueueIatRva = 0x6794158;
// ... and xapu.dll!XApuDequeueResult's. The decoded sound is changed when the game collects it here: a
// runner may decode on its own threads after XApuEnqueueCommand returns (vodka's LARP_AUDIO_ASYNC), and
// then only a result the game dequeues is sure to hold the decoded packet.
constexpr uintptr_t kDequeueIatRva = 0x6794148;
constexpr uint32_t kActivate = 1, kDeactivate = 2, kProcess = 3;
constexpr unsigned kRate = 48000;                  // the game's decode rate
constexpr size_t kRing = kRate * 8;                // 8 s of your music, stereo
constexpr uint64_t kLead = kRate * 45 / 100;       // a new stream starts this far behind the newest sample
constexpr uint64_t kTooOld = kRate * 4;            // a stream further behind than this jumps forward
// Spotify through the game comes in live, exactly as fast as it plays, while the game decodes ahead of
// what you hear: a live source starts further behind so the game never reads past the newest sample.
constexpr uint64_t kLeadLive = kRate * 80 / 100;
std::atomic<bool> g_live{false};
constexpr float kSameLength = 0.2f;                // seconds
constexpr uint8_t kCustomSource = 1;               // Custom's songs come from radio_back_country

using EnqueueFn = std::int32_t (__attribute__((ms_abi)) *)(void* handle, const std::uint8_t* command, std::uint32_t* total);
using DequeueFn = std::int32_t (__attribute__((ms_abi)) *)(void* handle, std::uint8_t* result);

LogFn g_log = nullptr;
uint64_t g_slot = 0;
std::atomic<EnqueueFn> g_next{nullptr};
uint64_t g_dq_slot = 0;
std::atomic<DequeueFn> g_dq_next{nullptr};
std::atomic<bool> g_on{false};

// ---- fingerprints: crc32(previous packet) << 32 | crc32(packet) -> catalog item (1-based) ----
std::vector<std::pair<uint64_t, uint32_t>> g_index;
uint32_t g_crc[256];

void crc_init()
{
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crc[i] = c;
    }
}

uint32_t crc32(const uint8_t* p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = g_crc[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// The DJ's own recordings (dj-index.lsix, made from the game's audio files by make_dj_index.py):
// 1 = Back Country's DJ lines at the end of songs. (2 was taken for song intros, but that part of the
// game's files is its horn and car alarm bank; the list no longer contains it.)
std::vector<std::pair<uint64_t, uint32_t>> g_dj_index;

uint32_t index_find(const std::vector<std::pair<uint64_t, uint32_t>>& index, uint64_t key)
{
    auto it = std::lower_bound(index.begin(), index.end(), std::make_pair(key, 0u));
    return it != index.end() && it->first == key ? it->second : 0;
}
uint32_t index_find(uint64_t key) { return index_find(g_index, key); }

// Long show (long_show): Custom's only track is one long show, so at its end the game starts the same show
// again in a new stream. That stream's first packet has no pair to look up, and the show doesn't begin with
// silent packets, so it is known by the packet's own CRC: the first half of the show's index keys (its first
// 64 packets are all there). Sorted; empty = no long show.
std::vector<uint32_t> g_show_crcs;
uint32_t g_show_item = 0;
bool is_show_packet(uint32_t crc) { return std::binary_search(g_show_crcs.begin(), g_show_crcs.end(), crc); }

bool load_index(const std::wstring& path, std::vector<std::pair<uint64_t, uint32_t>>& g_index)
{
    std::ifstream f(platform::path(path), std::ios::binary);
    if (!f) return false;
    static const char kMagic[8] = {'L', 'S', 'I', 'X', 1, 0, 0, 0};
    char hdr[12] = {};
    uint32_t n = 0;
    bool ok = static_cast<bool>(f.read(hdr, 12)) && std::memcmp(hdr, kMagic, 8) == 0;
    if (ok) {
        std::memcpy(&n, hdr + 8, 4);
        std::vector<uint8_t> raw(static_cast<size_t>(n) * 12);
        ok = n > 0 && static_cast<bool>(f.read(reinterpret_cast<char*>(raw.data()),
                                               static_cast<std::streamsize>(raw.size())));
        if (ok) {
            g_index.resize(n);
            for (uint32_t i = 0; i < n; ++i) {
                std::memcpy(&g_index[i].first, &raw[static_cast<size_t>(i) * 12], 8);
                std::memcpy(&g_index[i].second, &raw[static_cast<size_t>(i) * 12 + 8], 4);
            }
            if (!std::is_sorted(g_index.begin(), g_index.end())) std::sort(g_index.begin(), g_index.end());
        }
    }
    return ok;
}

// ---- song lengths ----
constexpr size_t kStations = sizeof(kStationHashes) / sizeof(kStationHashes[0]);
constexpr size_t kItems = sizeof(kCatalog) / sizeof(kCatalog[0]);
constexpr size_t kMaxCustomFeeds = 90;
std::atomic<float> g_custom_len{0.0f};
std::atomic<float> g_extra_len[kMaxCustomFeeds];
std::atomic<size_t> g_extra_count{0};
std::atomic<float> g_station_len[kStations];

std::atomic<unsigned long long> g_custom_song_ms{0};   // when Custom's current song started (tick time)
std::atomic<bool> g_custom_playing{false};              // Custom is heard (your car or a speaker near you)
std::atomic<long long> g_dj_muted{0};

// 0: not Custom's song. 1: Custom's song. 2: Custom's song, but a real station plays the very same song
// right now (Custom shares Back Country's songs), so the stream could be either.
int is_custom_song(float len)
{
    if (len <= 0) return 0;
    // Separate stations each have their own hidden song length; match the closest custom station.
    float best = 0.0f, dc = kSameLength + 1.0f;
    const auto consider = [&](float c) {
        if (c <= 0) return;
        const float d = std::fabs(c - len);
        if (d <= kSameLength && d < dc) {
            best = c;
            dc = d;
        }
    };
    consider(g_custom_len.load());
    const size_t extra = std::min(g_extra_count.load(std::memory_order_relaxed), kMaxCustomFeeds);
    for (size_t i = 0; i < extra; ++i) consider(g_extra_len[i].load(std::memory_order_relaxed));
    if (best <= 0) return 0;
    int result = 1;
    for (size_t i = 0; i < kStations; ++i) {
        const float v = g_station_len[i].load();
        if (v <= 0) continue;
        if (std::fabs(v - best) < 0.02f) result = 2;         // the same song as Custom's, on a real station
        else if (std::fabs(v - len) <= dc) return 0;         // another station's song of nearly the same length
    }
    return result;
}

// ---- your music: a ring of stereo float at 48 kHz ----
std::mutex g_ring_mu;
std::vector<float> g_ring(kRing * 2);
uint64_t g_written = 0;            // frames written so far
uint64_t g_flush_at = 0;           // frame where the newest song / skip starts
// Parked Spotify speaker: a second read cursor into the same live ring (PR #124). While it
// is active the game's own readers of our music are muted; on resume the ring jumps back to
// this cursor so the game carries on where the parked speaker stopped.
struct ParkedCursor { bool active = false; uint64_t cursor = 0; };
ParkedCursor g_parked;
std::atomic<unsigned long long> g_quiet_until{0};   // a skip / source change: its short gap isn't noted
// Where the game last read your music, and when (issue #30). Every few minutes the game ends the Back
// Country song Custom plays in and starts another, in a new stream: that stream carries on from here
// instead of jumping ahead, and the player holds still while no stream reads (see game_feed_hand_depth).
uint64_t g_hand_cursor = 0;
unsigned long long g_hand_ms = 0;
uint64_t g_hand_depth = 0;         // how far behind the newest sample that was
constexpr unsigned long long kHandKeepMs = 10000;   // a gap this long or longer: the music had moved on
unsigned g_in_rate = 0;
double g_in_pos = 1.0;             // resampler read position in g_work
std::vector<float> g_work;         // last 3 input frames, then the new ones (stereo)

// ---- decode streams ----
struct Stream {
    bool have_prev = false;
    uint32_t prev_crc = 0;
    bool custom = false;
    bool cursor_set = false;
    uint64_t cursor = 0;
    // Packets, matched and replaced ones (counters), the catalog item it plays, its channels.
    uint32_t packets = 0, matched = 0, replaced = 0, item = 0, ch = 0;
    bool dj = false;                 // silenced as Custom's DJ
    bool dj_noted = false;           // "left alone" logged once
    unsigned long long last_ms = 0;  // last packet
    bool ever_item = false;
    uint64_t short_frames = 0;       // frames in a row the music ran out (nothing new to play)
    bool refill = false;             // ran out: silent until some music is buffered again
    bool fade_in = false;            // ramp first ~3 ms after refill/underrun to avoid clicks
    // Custom's next song: the game starts its stream about 4.9 s early, and every song file begins with
    // 0.3-0.6 s of silence (3-byte packets) that has no fingerprint, so it was recognized late: that was the
    // stutter at each hidden-song change. The stream that is still in that silence when Custom's song ends is
    // taken as Custom's next song at once, and your music goes on in it without a break.
    uint64_t activated_us = 0;       // its Activate command (0: not seen)
    bool silent_only = true;         // every packet so far was one of those tiny silent ones
    bool next = false;               // taken as Custom's next song before its music could be recognized
    uint32_t next_real = 0;          // real packets since then that weren't recognized
    uint32_t next_wrong = 0;         // packets since then that matched another song than Custom's
    // Custom's next song: its first packet, held back until Custom's song ends (see take_held).
    struct Held { uint8_t b[128]; };
    bool hold = false;
    void* hold_h = nullptr;
    std::vector<Held> held;
    bool fresh = false;              // began right after Custom's hidden song was sent elsewhere
};
std::atomic<unsigned long long> g_switch_until{0};   // the plugin just sent Custom's hidden song elsewhere
unsigned long long g_refill_note_ms = 0;
unsigned g_refills = 0;
std::mutex g_st_mu;
std::unordered_map<uint64_t, Stream> g_streams;   // key: connection handle ^ stream id
std::atomic<unsigned long long> g_last_heard{0};
std::atomic<long long> g_replaced{0}, g_missed{0};

// Custom's current stream (under g_st_mu): its key, connection, last packet and position in your music.
uint64_t g_cur_key = 0;
uint64_t g_next_key = 0;     // the stream taken as Custom's next song (0: none)
void* g_cur_h = nullptr;
uint64_t g_cur_last_us = 0;
bool g_cur_tail = false;     // Custom's stream's latest packet was silent after real sound: its song file's end
uint64_t g_cur_cursor = 0;
bool g_cur_cursor_set = false;
// Time left in Custom's hidden song, from the game (script thread), and when it was read.
std::atomic<float> g_custom_left{-1.0f};
std::atomic<unsigned long long> g_custom_left_ms{0};
std::atomic<unsigned long long> g_custom_change_ms{0};   // the game's track for Custom changed
constexpr uint32_t kSilentPacket = 24;   // packets shorter than this are the song file's leading silence

inline unsigned long long elapsed_ms(unsigned long long now, unsigned long long then) noexcept
{
    return now >= then ? now - then : 0ull;
}

// Custom's hidden song is at its very end: the game's clock for it counts down to under 0.15 s (read every
// game tick), or the game has just changed its track. (Its stream can pause for 25 ms or more mid-song.)
bool custom_song_ending()
{
    const unsigned long long ms = platform::ticks();
    const unsigned long long read = g_custom_left_ms.load();
    const float left = g_custom_left.load();
    const unsigned long long age = elapsed_ms(ms, read);
    if (left >= 0.0f && left < 0.5f && age < 1500 && left - age / 1000.0f < 0.15f) return true;
    const unsigned long long change = g_custom_change_ms.load();
    return change && elapsed_ms(ms, change) < 1500;
}
// Custom's stream has finished its song (under g_st_mu): it is gone or no longer Custom's, or its last packet
// was the song file's closing silence. The next song is handed over at once: its first packets must be
// decoded before the old song's sound runs out, or the game starts it a little late (a 25-55 ms hole). Its
// real packets can be 25-30 ms apart near the end, so a pause alone counts only after 60 ms (the long show
// has no closing silence: its end is found this way).
bool cur_song_done(uint64_t now_us)
{
    const auto cur = g_streams.find(g_cur_key);
    if (cur == g_streams.end() || !cur->second.custom) return true;
    const uint64_t quiet = now_us - g_cur_last_us;
    return g_cur_tail || quiet > 60000u;
}
// Streams started on Custom's connection 4.6-5.2 s before Custom's song ends (under g_st_mu). Hundreds of
// other sounds start there too; only those whose first packet is a song file's leading silence (or the long
// show's first packet) are held.
std::vector<uint64_t> g_holds;
std::atomic<size_t> g_hold_count{0};
constexpr size_t kMaxHeld = 8;

uint64_t clock_us()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint64_t stream_key(void* h, uint32_t stream) { return (uint64_t)(uintptr_t)h * 0x9E3779B97F4A7C15ull ^ stream; }

// Direct in-process access for live XApu buffers: avoids process_vm_readv/writev
// kernel syscalls (and Linux mmap_lock contention) on GTA VI's real-time audio threads.
inline bool valid_ptr(const void* p)
{
    return reinterpret_cast<uintptr_t>(p) >= 0x10000u;
}

inline bool safe_read(void* dst, const void* src, size_t n)
{
    if (!n) return true;
    if (!valid_ptr(dst) || !valid_ptr(src)) return false;
    std::memcpy(dst, src, n);
    return true;
}

inline bool safe_write(void* dst, const void* src, size_t n)
{
    if (!n) return true;
    if (!valid_ptr(dst) || !valid_ptr(src)) return false;
    std::memcpy(dst, src, n);
    return true;
}

inline bool safe_zero(void* dst, size_t n)
{
    if (!n) return true;
    if (!valid_ptr(dst)) return false;
    std::memset(dst, 0, n);
    return true;
}

// Writes `frames` of your music for this stream into the game's decoded buffer.
void fill(Stream& s, float* out, uint32_t frames, uint32_t ch)
{
    static thread_local std::vector<float> tmp;
    tmp.assign((size_t)frames * ch, 0.0f);
    {
        std::lock_guard<std::mutex> lk(g_ring_mu);
        if (g_parked.active) {
            safe_zero(out, static_cast<size_t>(frames) * ch * sizeof(float));
            return;
        }
        const uint64_t w = g_written;
        const uint64_t lead = g_live.load() ? kLeadLive : kLead;
        bool placed = false;
        if (!s.cursor_set || s.cursor + kTooOld < w || s.cursor > w) {
            const unsigned long long now = platform::ticks();
            const unsigned long long gap = g_hand_ms ? now - g_hand_ms : ~0ull;
            const bool carry = gap < kHandKeepMs && g_hand_cursor <= w && g_hand_cursor + kTooOld >= w;
            // A live source can't hold still, and starting where the last stream stopped would add every gap to the
            // delay: it carries on as far behind as it was.
            const bool live = g_live.load();
            const uint64_t behind = carry && live ? std::clamp(g_hand_depth, lead / 2, lead) : lead;
            s.cursor = carry && !live ? g_hand_cursor : (w > behind ? w - behind : 0);
            s.cursor_set = true;
            s.refill = false;
            placed = true;
            // A new stream takes over from one that stopped (not a second radio playing alongside).
            if (g_log && g_custom_playing.load() && gap >= 60 && gap != ~0ull) {
                static int s_notes = 200;
                if (s_notes-- > 0)
                    g_log(carry ? "game-sound: the game switched Custom's song after a %llu ms gap; your music carries on"
                                : "game-sound: the game switched Custom's song after a %llu ms gap; your music had moved on",
                          gap);
            }
        }
        bool flushed = false;
        if (s.cursor < g_flush_at) { s.cursor = g_flush_at; flushed = true; }   // skipped: old audio is not played out
        // Nothing queued yet (just turned on or flushed): wait for half the lead before playing
        // instead of consuming a single crumb and immediately underrunning.
        if ((placed || flushed) && w - s.cursor < lead / 2) {
            s.refill = true;
            s.fade_in = true;
        }
        // After running out: stay silent until half the lead is buffered again. Reading each bit the moment
        // it arrived kept the stream at the very edge, so it ran out again and again: heard as crackling.
        if (s.refill && w - s.cursor >= lead / 2) {
            s.refill = false;
            s.fade_in = true;
        }
        uint32_t i = 0;
        for (; !s.refill && i < frames && s.cursor < w; ++i, ++s.cursor) {
            const size_t k = (size_t)(s.cursor % kRing) * 2;
            if (ch == 2) { tmp[i * 2] = g_ring[k]; tmp[i * 2 + 1] = g_ring[k + 1]; }
            else tmp[i] = 0.5f * (g_ring[k] + g_ring[k + 1]);
        }
        constexpr uint32_t kFadeFrames = 144; // ~3 ms at 48 kHz
        if (s.fade_in && i > 0) {
            const uint32_t ramp = std::min(i, kFadeFrames);
            for (uint32_t k = 0; k < ramp; ++k) {
                const float g = static_cast<float>(k + 1) / static_cast<float>(ramp);
                if (ch == 2) { tmp[k * 2] *= g; tmp[k * 2 + 1] *= g; }
                else tmp[k] *= g;
            }
            s.fade_in = false;
        }
        if (i > 0 && i < frames) {
            const uint32_t ramp = std::min(i, kFadeFrames);
            const uint32_t start = i - ramp;
            for (uint32_t k = 0; k < ramp; ++k) {
                const float g = static_cast<float>(ramp - 1 - k) / static_cast<float>(ramp);
                const uint32_t idx = start + k;
                if (ch == 2) { tmp[idx * 2] *= g; tmp[idx * 2 + 1] *= g; }
                else tmp[idx] *= g;
            }
            s.fade_in = true;
        }
        if (i > 0) { g_hand_cursor = s.cursor; g_hand_ms = platform::ticks(); g_hand_depth = w - s.cursor; }
        // The music ran out while Custom plays (the player fell behind): note gaps you'd hear.
        if (i < frames && g_custom_playing.load()) {
            if (!s.refill) {
                s.refill = true;
                s.fade_in = true;
                ++g_refills;
                if (g_log && platform::ticks() > g_quiet_until.load() && platform::ticks() - g_refill_note_ms > 60000) {
                    g_refill_note_ms = platform::ticks();
                    g_log("game-sound: Custom's sound ran short (%u time(s) so far)%s; a short gap while it buffers",
                          g_refills, g_live.load() ? " on a live source" : "");
                }
            }
            s.short_frames += frames - i;
        } else if (i == frames && s.short_frames) {
            if (s.short_frames > kRate * 3 / 10 && g_log && platform::ticks() > g_quiet_until.load())
                g_log("game-sound: Custom's sound ran out for %.1f s (the player fell behind)", s.short_frames / (double)kRate);
            s.short_frames = 0;
        }
    }
    safe_write(out, tmp.data(), tmp.size() * sizeof(float));
}

// A PROCESS command whose decoded sound is changed when the game dequeues its result.
struct Pending {
    uint64_t key = 0;        // stream_key(handle, stream)
    uint32_t stream = 0, sequence = 0;
    bool custom = false, dj = false;
    uintptr_t out = 0;
    uint32_t frames = 0, out_len = 0;
};
std::unordered_map<void*, std::deque<Pending>> g_pending;   // by connection handle, in enqueue order
std::atomic<uint32_t> g_pending_count{0};
constexpr size_t kMaxPending = 1024;                        // per connection; older ones are dropped
std::atomic<long long> g_unmatched{0};

inline void pending_push(void* h, const Pending& item)
{
    auto& q = g_pending[h];
    if (q.size() >= kMaxPending) {
        q.pop_front();
        g_pending_count.fetch_sub(1, std::memory_order_relaxed);
    }
    q.push_back(item);
    g_pending_count.fetch_add(1, std::memory_order_release);
}

inline void pending_erase(std::deque<Pending>& q, std::deque<Pending>::iterator it)
{
    q.erase(it);
    g_pending_count.fetch_sub(1, std::memory_order_release);
}

// ---- Custom's next song: its first packet, held back ----
// The game decodes the first 6 packets (120 ms) of Custom's next song the moment it starts that stream,
// about 5 s early, and plays them first when the song begins. Your music for them doesn't exist yet then
// (it is what plays 5 s later), so they were heard as a 120 ms hole whenever the new song began right as
// the old one ended. The game sends each of those packets only after the previous one's result, so holding
// back the first holds them all: it goes to the decoder when Custom's song ends, and the rest follow, all
// with your music.
// Called with g_st_mu held: takes the held packets out of the stream; with `music`, queued for your music.
std::vector<Stream::Held> take_held(Stream& s, uint64_t key, void* h, bool music)
{
    std::vector<Stream::Held> out;
    out.swap(s.held);
    s.hold = false;
    for (size_t i = 0; i < g_holds.size(); ++i)
        if (g_holds[i] == key) { g_holds.erase(g_holds.begin() + i); break; }
    g_hold_count = g_holds.size();
    if (music) {
        for (const auto& c : out) {
            uint32_t stream, sequence, frames, out_len;
            uintptr_t out_ptr;
            memcpy(&stream, c.b + 4, 4);
            memcpy(&sequence, c.b + 8, 4);
            memcpy(&frames, c.b + 36, 4);
            memcpy(&out_len, c.b + 52, 4);
            memcpy(&out_ptr, c.b + 56, 8);
            if (!out_ptr || !frames) continue;
            pending_push(h, Pending{key, stream, sequence, true, false, out_ptr, frames, out_len});
        }
    }
    return out;
}

// Sends held packets to the decoder, in order. Called without g_st_mu.
void send_held(void* h, std::vector<Stream::Held>& cmds)
{
    const EnqueueFn next = g_next.load();
    if (!next) { cmds.clear(); return; }
    for (auto& c : cmds) {
        uint32_t total = 0;
        const std::int32_t hr = next(h, c.b, &total);
        if (hr < 0) {
            uintptr_t out_ptr;
            memcpy(&out_ptr, c.b + 56, 8);
            std::lock_guard<std::mutex> lk(g_st_mu);
            auto& q = g_pending[h];
            for (auto it = q.begin(); it != q.end(); ++it)
                if (it->out == out_ptr) { pending_erase(q, it); break; }
        }
    }
    cmds.clear();
}

// Sends the held packets when Custom's song has ended (with your music), or unchanged when holding them
// no longer makes sense. Called on the decoder's threads, without g_st_mu.
void hold_tick()
{
    if (!g_hold_count.load()) return;
    struct Send { void* h; std::vector<Stream::Held> cmds; };
    std::vector<Send> sends;
    {
        std::lock_guard<std::mutex> lk(g_st_mu);
        const uint64_t now_us = clock_us();
        const bool playing = g_custom_playing.load();
        // Ended: Custom's song is at its very end and its stream has finished it (cur_song_done).
        bool ended = false;
        if (playing && custom_song_ending()) ended = cur_song_done(now_us);
        // Custom's next song: of the streams holding a packet, the one started closest to 4.9 s ago.
        uint64_t best = 0;
        double best_off = 1e18;
        for (const uint64_t k : std::vector<uint64_t>(g_holds)) {
            const auto it = g_streams.find(k);
            if (it == g_streams.end() || it->second.held.empty() || k == g_cur_key) continue;
            const double off = std::fabs((double)(now_us - it->second.activated_us) - 4900000.0);
            if (off < best_off) { best_off = off; best = k; }
        }
        if (!ended) best = 0;
        for (const uint64_t k : std::vector<uint64_t>(g_holds)) {
            const auto it = g_streams.find(k);
            if (it == g_streams.end()) {
                for (size_t i = 0; i < g_holds.size(); ++i)
                    if (g_holds[i] == k) { g_holds.erase(g_holds.begin() + i); break; }
                g_hold_count = g_holds.size();
                continue;
            }
            Stream& s = it->second;
            void* const h = s.hold_h;
            if (k == best) {
                const double after = (now_us - g_cur_last_us) / 1000.0;
                s.next = true;
                s.cursor = g_cur_cursor;
                s.cursor_set = g_cur_cursor_set;
                g_next_key = k;
                g_cur_last_us = now_us;
                g_cur_tail = false;
                if (g_log) g_log("game-sound: Custom's next song started; your music carries on in it from its first packet (%.0f ms after the last one's sound)", after);
                sends.push_back({h, take_held(s, k, h, true)});
            } else if (ended || !playing || now_us - s.activated_us > 8000000) {
                // Another stream was Custom's next song, Custom stopped, or Custom's song didn't end within 8 s.
                sends.push_back({h, take_held(s, k, h, false)});
            }
        }
    }
    for (auto& sd : sends)
        if (!sd.cmds.empty()) send_held(sd.h, sd.cmds);
}

// Fingerprints one packet (CRC already computed lock-free outside g_st_mu) and decides
// what happens to its decoded sound. Called with g_st_mu held.
void analyse(Stream& s, uint32_t frames, bool have_crc, uint32_t crc, uint32_t out_len)
{
    if (have_crc) {
        if (s.have_prev) {
            if (const uint32_t item = index_find((uint64_t)s.prev_crc << 32 | crc); item >= 1 && item <= kItems) {
                // A stream plays one recording from start to end: once it is Custom's song, it stays so.
                // When a real station plays the same song too, the first stream found is Custom's.
                // Custom's songs come only from Back Country: another station's song of about the same length
                // (EOO, 204.32 s, against PICKUP_MAN, 204.38 s) is not Custom's, however close the lengths are.
                // With the long show (long_show), Custom's only track is that show, so it counts too.
                bool custom;
                const bool show_own = g_show_item && item == g_show_item;
                const bool own = kCatalog[item - 1].station == kCustomSource || show_own;
                const int m = own ? is_custom_song(kCatalog[item - 1].seconds) : 0;
                if (s.custom && s.item == item) custom = true;
                else if (m == 2) {
                    // Back Country plays the same song right now: it can only be Custom's with Custom tuned.
                    // (A stream taken as Custom's next track can play the same recording as the one ending: the
                    // long show starts again. The old stream doesn't make it someone else's.)
                    custom = g_custom_playing.load();
                    for (const auto& kv : g_streams)
                        if (&kv.second != &s && kv.second.custom && kv.second.item == item && !s.next) { custom = false; break; }
                } else custom = m == 1;
                // Fallback: the game's track length for Custom can lag (the radio switched back on, a
                // load), and then nothing matched. While Custom is the radio you hear and no stream is
                // Custom's, a Back Country song (Custom's songs come from it) that the real Back Country
                // isn't playing right now is Custom's.
                const CatItem& ci = kCatalog[item - 1];
                if (!custom && !s.custom && ci.station == kCustomSource && !strcmp(ci.role, "music") &&
                    g_custom_playing.load() &&
                    std::fabs(g_station_len[kCustomSource].load() - ci.seconds) > kSameLength) {
                    const unsigned long long now = platform::ticks();
                    bool other = false;
                    // (A stream taken as Custom's next song counts too: a nearby radio's new Back Country song
                    // could be taken here while Custom's real next song is still in its silence.)
                    for (const auto& kv : g_streams)
                        if (&kv.second != &s && (kv.second.custom || kv.second.next) && now - kv.second.last_ms < 1000) {
                            other = true;
                            break;
                        }
                    if (!other) {
                        custom = true;
                        if (g_log) g_log("game-sound: recognized Custom's song by its station (the game's length for it lagged)");
                    }
                }
                // Every cloned station plays the same hidden long show. The title reports a
                // per-station duration only for the station it considers current, so an extra
                // clone's length can be 0 while it is playing; match the show by its track instead.
                if (!custom && !s.custom && show_own && g_custom_playing.load()) {
                    custom = true;
                    if (g_log) g_log("game-sound: matched Custom's hidden show on an extra station");
                }
                if (custom != s.custom && g_log)
                    g_log("game-sound: a stream %s Custom's song (%s, %.1f s)", custom ? "plays" : "no longer plays",
                          kCatalog[item - 1].title, kCatalog[item - 1].seconds);
                // A stream taken as Custom's next song is given back only when several packets agree it is
                // another song: one packet pair can match another song by chance (seen at a song's start).
                if (s.next) {
                    if (custom) {
                        s.next = false;
                    } else if (++s.next_wrong >= 5) {
                        if (g_log) g_log("game-sound: the stream taken as Custom's next song plays %s instead; given back", kCatalog[item - 1].title);
                        s.next = false;
                    }
                }
                s.custom = custom;
                s.item = item;
                s.ever_item = true;
                ++s.matched;
            }
        }
        // Custom's DJ: one of the DJ's own recordings while Custom is near you. Nothing else can match:
        // dialogue, people and other stations are different recordings. (A real Back Country radio right
        // next to Custom loses its DJ lines too: they are the same recordings.)
        if (s.have_prev && !s.custom && !s.ever_item && !g_dj_index.empty()) {
            const uint64_t key = (uint64_t)s.prev_crc << 32 | crc;
            if (const uint32_t which = index_find(g_dj_index, key)) {
                const unsigned long long now = platform::ticks();
                const unsigned long long song_ms = g_custom_song_ms.load();
                const double into = song_ms ? (now - song_ms) / 1000.0 : -1.0;
                static std::atomic<int> s_dj_logs{300};
                if (!s.dj) {
                    // The DJ list holds only the DJ's own lines, so a match while Custom is near is the DJ.
                    // (A window around the song's start and end was tried: the song's start time isn't
                    // known well enough, and it let real DJ lines through.)
                    if (g_custom_playing.load()) {
                        s.dj = true;
                        ++g_dj_muted;
                        if (g_log && s_dj_logs.fetch_sub(1) > 0)
                            g_log("game-sound: silenced Custom's DJ (%s), %.1f s into Custom's song",
                                  which == 1 ? "end-of-song line" : "song intro", into);
                    } else if (!s.dj_noted && g_log && s_dj_logs.fetch_sub(1) > 0) {
                        s.dj_noted = true;
                        g_log("game-sound: the DJ's recording plays but Custom isn't near you; left alone");
                    }
                }
            }
        }
        s.prev_crc = crc;
        s.have_prev = true;
    } else {
        s.have_prev = false;
    }

    s.last_ms = platform::ticks();
    ++s.packets;
    if (frames) s.ch = out_len / (4 * frames) >= 2 ? 2 : 1;
}

// Changes one decoded packet: silence for the DJ, your music for Custom's song. Called with g_st_mu held.
void apply(const Pending& p)
{
    if (!p.out || !p.frames) return;
    const auto it = g_streams.find(p.key);
    if (it == g_streams.end()) {
        // Stream was already deactivated before this result dequeued; avoid recreating a zombie entry.
        if (p.dj) {
            const uint32_t ch = p.out_len / (4 * p.frames) >= 2 ? 2 : 1;
            safe_zero(reinterpret_cast<void*>(p.out), (std::min)(p.out_len, p.frames * 4u * ch));
        }
        return;
    }
    Stream& s = it->second;
    if (p.dj) {
        const uint32_t ch = s.ch ? s.ch : 1;
        safe_zero(reinterpret_cast<void*>(p.out), (std::min)(p.out_len, p.frames * 4u * ch));
    }
    if (p.custom) {
        ++s.replaced;
        const uint32_t ch = p.out_len / (4 * p.frames) >= 2 ? 2 : 1;
        const uint32_t n = (std::min)(p.frames, p.out_len / (4 * ch));
        fill(s, reinterpret_cast<float*>(p.out), n, ch);
        if (p.key == g_cur_key || p.key == g_next_key) {
            g_cur_cursor = s.cursor;
            g_cur_cursor_set = s.cursor_set;
        }
        g_last_heard = platform::ticks();
        ++g_replaced;
    }
}

extern "C" __attribute__((ms_abi)) std::int32_t hooked_enqueue(void* h, const uint8_t* cmd, uint32_t* total)
{
    const EnqueueFn next = g_next.load();
    uint8_t c[64];
    if (!g_on.load() || !cmd || !safe_read(c, cmd, sizeof c)) return next(h, cmd, total);
    hold_tick();
    uint32_t kind, stream, sequence;
    memcpy(&kind, c, 4);
    memcpy(&stream, c + 4, 4);
    memcpy(&sequence, c + 8, 4);
    if (kind != kActivate && kind != kDeactivate && kind != kProcess) return next(h, cmd, total);

    const uint64_t key = stream_key(h, stream);
    if (kind != kProcess) {
        {   // A packet held back for this stream goes first, unchanged.
            std::vector<Stream::Held> flush;
            {
                std::lock_guard<std::mutex> lk(g_st_mu);
                const auto it = g_streams.find(key);
                if (it != g_streams.end() && it->second.hold) flush = take_held(it->second, key, h, false);
            }
            if (!flush.empty()) send_held(h, flush);
        }
        const std::int32_t hr = next(h, cmd, total);
        std::lock_guard<std::mutex> lk(g_st_mu);
        if (kind == kDeactivate) {
            g_streams.erase(key);
            if (g_cur_key == key) g_cur_key = 0;
            if (g_next_key == key) g_next_key = 0;
            return hr;
        }
        if (g_streams.size() > 512) {
            const unsigned long long now_ms = platform::ticks();
            const uint64_t now_us = clock_us();
            for (auto it = g_streams.begin(); it != g_streams.end();) {
                const bool stale = it->second.last_ms
                    ? elapsed_ms(now_ms, it->second.last_ms) > 30000
                    : (now_us >= it->second.activated_us && now_us - it->second.activated_us > 30000000ull);
                if (it->first != key && it->first != g_cur_key && it->first != g_next_key &&
                    !it->second.hold && stale) {
                    it = g_streams.erase(it);
                } else {
                    ++it;
                }
            }
        }
        g_streams[key] = Stream{};
        g_streams[key].activated_us = clock_us();
        // Custom's next song: started on Custom's connection 4.87-4.98 s before Custom's song ends. Every
        // stream started in that window is a candidate until its first packet shows whether it is a song.
        if (kind == kActivate && h == g_cur_h && g_cur_key && key != g_cur_key && g_custom_playing.load()) {
            const unsigned long long ms = platform::ticks();
            const unsigned long long left_ms = g_custom_left_ms.load();
            const unsigned long long age = elapsed_ms(ms, left_ms);
            const float left = g_custom_left.load() - age / 1000.0f;
            const uint64_t now_us = clock_us();
            if (left_ms && left >= 4.6f && left <= 5.2f && age < 1500 &&
                now_us >= g_cur_last_us && now_us - g_cur_last_us < 1000000 &&
                g_holds.size() < 64) {
                Stream& s = g_streams[key];
                s.hold = true;
                s.hold_h = h;
                g_holds.push_back(key);
                g_hold_count = g_holds.size();
            }
        }
        return hr;
    }

    // Process: { id[24], pitch_ramp, target_pitch, first_frame, frame_count, input_length, input*, output_length, output* }
    uint32_t frames, in_len, out_len;
    uintptr_t in_ptr, out_ptr;
    memcpy(&frames, c + 36, 4);
    memcpy(&in_len, c + 40, 4);
    memcpy(&in_ptr, c + 44, 8);
    memcpy(&out_len, c + 52, 4);
    memcpy(&out_ptr, c + 56, 8);

    // Compute packet CRC lock-free before acquiring g_st_mu so other audio decoder threads
    // (including built-in game world radios and SFX) never stall on CRC hashing.
    bool have_pkt_crc = false;
    uint32_t pkt_crc = 0;
    if (in_ptr && in_len >= 24 && in_len <= 4096 && valid_ptr(reinterpret_cast<const void*>(in_ptr))) {
        pkt_crc = crc32(reinterpret_cast<const uint8_t*>(in_ptr), in_len);
        have_pkt_crc = true;
    }

    // Decide before the packet is queued: a runner that decodes on its own threads may hand the result
    // to the game (on another thread) before XApuEnqueueCommand even returns.
    bool queued = false;
    bool hold_this = false;
    std::vector<Stream::Held> flush;
    bool skipped = false;
    {
        std::lock_guard<std::mutex> lk(g_st_mu);
        if (!g_on.load(std::memory_order_acquire)) {
            skipped = true;
        } else {
            Stream& s = g_streams[key];
            analyse(s, frames, have_pkt_crc, pkt_crc, out_len);
        const uint64_t now_us = clock_us();
        const bool silent = in_len < kSilentPacket;
        if (!silent) s.silent_only = false;
        if (s.hold) {
            // The long show's first packet: the show starting again (it has real sound, so it isn't silent).
            const bool show_start = s.held.empty() && s.have_prev && is_show_packet(s.prev_crc);   // (s.hold: no packet yet)
            if (s.held.size() < kMaxHeld && ((silent && s.silent_only) || show_start) && now_us - s.activated_us < 500000) {
                Stream::Held hc{};
                if (!safe_read(hc.b, cmd, sizeof hc.b)) memcpy(hc.b, c, sizeof c);
                s.held.push_back(hc);
                hold_this = true;   // sent to the decoder when Custom's song ends (hold_tick)
            } else {
                // The game wants more of it before Custom's song ended: it goes on as it always did.
                flush = take_held(s, key, h, false);
            }
        }
        if (hold_this) {
        } else if (s.custom && key == g_cur_key && silent && g_next_key && g_next_key != key) {
            // The old song's closing silence after its next song was handed over: nothing changes.
        } else if (s.custom) {
            // The old song played on after all (a stall, not its end): the stream taken as its next song
            // goes back to the game. Only the old stream itself playing on counts; another stream found to
            // be Custom's doesn't.
            if (g_next_key && g_next_key != key && key == g_cur_key) {
                const auto nx = g_streams.find(g_next_key);
                if (nx != g_streams.end() && nx->second.next) {
                    nx->second.next = false;
                    if (g_log) g_log("game-sound: Custom's song went on; the stream taken as its next song is given back");
                }
            }
            // While a next song is pending, a third stream found to be Custom's (another radio on Custom)
            // doesn't take over the place of Custom's current stream.
            const bool third = g_next_key && key != g_next_key && key != g_cur_key;
            if (!third) {
                if (key == g_cur_key || key == g_next_key) g_next_key = 0;
                g_cur_key = key;
                g_cur_h = h;
                g_cur_last_us = now_us;
                g_cur_tail = silent && !s.silent_only;
                g_cur_cursor = s.cursor;
                g_cur_cursor_set = s.cursor_set;
            }
        } else if (s.next) {
            g_cur_last_us = now_us;   // the stream carrying your music now
            g_cur_tail = false;
            g_cur_cursor = s.cursor;
            if (!silent && ++s.next_real > 100) {   // 2 s of real sound that isn't a known song: not Custom's
                s.next = false;
                if (g_log) g_log("game-sound: the stream taken as Custom's next song wasn't recognized; given back");
            }
        } else if (silent && s.silent_only && s.activated_us && g_cur_key && key != g_cur_key && h == g_cur_h &&
                   g_custom_playing.load()) {
            // No packet was held (Custom was tuned in late, say): Custom's stream has finished its song
            // (cur_song_done) at the end of its song, and this stream was started 2-8 s before (the game starts
            // the next song about 4.9 s early; a stream started just now is some other sound): it is Custom's
            // next song.
            const uint64_t age = now_us - s.activated_us;
            if (custom_song_ending() && cur_song_done(now_us) && now_us - g_cur_last_us < 2000000 && age >= 2000000 &&
                age <= 8000000) {
                bool other = false;   // only one such stream, or it isn't clear which one is Custom's
                for (const auto& kv : g_streams)
                    if (kv.first != key && kv.second.next) { other = true; break; }
                if (!other) {
                    s.next = true;
                    g_next_key = key;
                    s.cursor = g_cur_cursor;
                    s.cursor_set = g_cur_cursor_set;
                    if (g_log) g_log("game-sound: Custom's next song started; your music carries on in it (%.0f ms after the last one's sound)",
                                     (now_us - g_cur_last_us) / 1000.0);
                    g_cur_last_us = now_us;
                    g_cur_tail = false;
                }
            }
        }
        // Custom's hidden song was just taken back (PR #75, only with long_show=0): it goes on in a new stream, which
        // is only recognized after some packets. They would be heard as a burst of the game's own song, so a stream
        // born now stays silent until then. Songs are stereo: the game's effects, which are mono, are left alone.
        const bool switching = platform::ticks() < g_switch_until.load();
        if (s.packets == 1) s.fresh = switching && s.ch == 2;
        const bool unknown = s.fresh && switching && !s.custom && !s.next &&
                             (!s.ever_item || kCatalog[s.item - 1].station == kCustomSource);
        if (!hold_this && (s.custom || s.next || s.dj || unknown) && out_ptr && frames) {
            pending_push(h, Pending{key, stream, sequence, s.custom || s.next, s.dj || unknown, out_ptr, frames, out_len});
            queued = true;
        }
        }
    }
    if (skipped) return next(h, cmd, total);
    if (!flush.empty()) send_held(h, flush);
    if (hold_this) return 0;   // queued later, by hold_tick
    const std::int32_t hr = next(h, cmd, total);
    if (hr < 0 && queued) {
        // Not queued after all (queue full, bad stream): its sound never comes.
        std::lock_guard<std::mutex> lk(g_st_mu);
        auto& q = g_pending[h];
        for (auto it = q.end(); it != q.begin();) {
            --it;
            if (it->key == key && it->sequence == sequence && it->out == out_ptr) { pending_erase(q, it); break; }
        }
    }
    return hr;
}

// XApuDequeueResult: the game collects one finished command. Its result starts with the command's id
// { kind, stream, sequence, options, context }; the decoded sound is in the game's buffer by now.
std::int32_t dequeue_inner(void* h, uint8_t* result);

extern "C" __attribute__((ms_abi)) std::int32_t hooked_dequeue(void* h, uint8_t* result)
{
    const std::int32_t hr = dequeue_inner(h, result);
    if (g_on.load()) hold_tick();   // a held packet may be due now that a result came back
    return hr;
}

std::int32_t dequeue_inner(void* h, uint8_t* result)
{
    const DequeueFn next = g_dq_next.load();
    const std::int32_t hr = next(h, result);
    if (hr != 0 || !result || !g_on.load(std::memory_order_relaxed) ||
        g_pending_count.load(std::memory_order_acquire) == 0)
        return hr;
    uint8_t id[12];
    if (!safe_read(id, result, sizeof id)) return hr;
    uint32_t kind, stream, sequence;
    memcpy(&kind, id, 4);
    memcpy(&stream, id + 4, 4);
    memcpy(&sequence, id + 8, 4);
    if (kind != kProcess) return hr;

    std::lock_guard<std::mutex> lk(g_st_mu);
    auto pit = g_pending.find(h);
    if (pit == g_pending.end() || pit->second.empty()) return hr;
    auto& q = pit->second;
    // Results come in the order commands were queued; match the stream and its command's number.
    auto found = q.end();
    for (auto it = q.begin(); it != q.end(); ++it)
        if (it->stream == stream && it->sequence == sequence) { found = it; break; }
    if (found == q.end()) {
        ++g_unmatched;
        return hr;
    }
    apply(*found);
    pending_erase(q, found);
    return hr;
}

bool patch_slot(uint64_t slot, uint64_t replacement, uint64_t* old)
{
    if (!slot) return false;
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return false;
    std::ifstream maps("/proc/self/maps");
    if (!maps) return false;
    int prot = -1;
    std::string line;
    while (std::getline(maps, line)) {
        unsigned long long start = 0, end = 0;
        char perms[8] = {};
        if (std::sscanf(line.c_str(), "%llx-%llx %4s", &start, &end, perms) != 3) continue;
        if (slot < start || slot >= end || end - slot < sizeof(uint64_t)) continue;
        int flags = 0;
        if (perms[0] == 'r') flags |= PROT_READ;
        if (perms[1] == 'w') flags |= PROT_WRITE;
        if (perms[2] == 'x') flags |= PROT_EXEC;
        if (!flags) return false;
        prot = flags;
        break;
    }
    if (prot < 0) return false;
    const uint64_t page = slot & ~(static_cast<uint64_t>(page_size) - 1);
    const size_t length = static_cast<size_t>(page_size);
    if (mprotect(reinterpret_cast<void*>(page), length, prot | PROT_WRITE) != 0) return false;
    const uint64_t previous = __atomic_exchange_n(reinterpret_cast<uint64_t*>(slot), replacement, __ATOMIC_SEQ_CST);
    if (old) *old = previous;
    if (mprotect(reinterpret_cast<void*>(page), length, prot) != 0) return false;
    return true;
}

} // namespace

bool game_audio_install(LogFn log, const std::wstring& index_path, uint64_t base)
{
    g_log = log;
    if (g_slot) return true;
    if (!base) {
        if (log) log("game-sound: the game was not found in memory");
        return false;
    }
    const uint64_t enqueue_slot = base + kEnqueueIatRva;
    const uint64_t dequeue_slot = base + kDequeueIatRva;
    uint64_t enqueue_target = 0, dequeue_target = 0;
    if (!safe_read(&enqueue_target, reinterpret_cast<const void*>(enqueue_slot), sizeof enqueue_target) ||
        !safe_read(&dequeue_target, reinterpret_cast<const void*>(dequeue_slot), sizeof dequeue_target) ||
        !enqueue_target || !dequeue_target) {
        if (log) log("game-sound: the game's audio decoder import is not where expected (another game version?)");
        return false;
    }
    crc_init();
    g_index.clear();
    g_dj_index.clear();
    if (!load_index(index_path, g_index)) {
        const std::string path_text = platform::narrow(index_path);
        if (log) log("game-sound: fingerprint index %s missing or unreadable", path_text.c_str());
        return false;
    }
    const std::filesystem::path dj_path = platform::path(index_path).parent_path() / "dj-index.lsix";
    const bool dj_loaded = load_index(platform::path_text(dj_path), g_dj_index);
    g_work.assign(3 * 2, 0.0f);
    g_next = reinterpret_cast<EnqueueFn>(enqueue_target);
    g_dq_next = reinterpret_cast<DequeueFn>(dequeue_target);
    uint64_t old = 0;
    if (!patch_slot(enqueue_slot, reinterpret_cast<uint64_t>(&hooked_enqueue), &old)) {
        g_next = nullptr;
        g_dq_next = nullptr;
        if (log) log("game-sound: cannot change the decoder import");
        return false;
    }
    const uint64_t old_enqueue = old;
    if (!patch_slot(dequeue_slot, reinterpret_cast<uint64_t>(&hooked_dequeue), &old)) {
        uint64_t ignored = 0;
        patch_slot(enqueue_slot, old_enqueue, &ignored);
        g_next = nullptr;
        g_dq_next = nullptr;
        if (log) log("game-sound: cannot wrap the decoder's result import; Custom is not heard through the game");
        return false;
    }
    g_slot = enqueue_slot;
    g_dq_slot = dequeue_slot;
    g_on = true;
    if (log) log("game-sound: on (%zu fingerprints, %zu songs); Custom is heard through the game's own sound", g_index.size(), kItems);
    if (dj_loaded) {
        if (log) log("game-sound: DJ silencer ready (%zu fingerprints of the DJ's own recordings)", g_dj_index.size());
    } else if (log) {
        log("game-sound: dj-index.lsix missing; the DJ is not silenced");
    }
    return true;
}

void game_audio_uninstall()
{
    {   // Held packets go to the decoder unchanged.
        std::vector<std::pair<void*, std::vector<Stream::Held>>> f;
        {
            std::lock_guard<std::mutex> lk(g_st_mu);
            for (const uint64_t k : std::vector<uint64_t>(g_holds)) {
                const auto it = g_streams.find(k);
                if (it != g_streams.end() && it->second.hold)
                    f.emplace_back(it->second.hold_h, take_held(it->second, k, it->second.hold_h, false));
            }
            g_holds.clear();
            g_hold_count = 0;
        }
        for (auto& x : f)
            if (!x.second.empty()) send_held(x.first, x.second);
    }
    g_on = false;
    if (g_slot) {
        uint64_t old = 0;
        (void)patch_slot(g_slot, reinterpret_cast<uint64_t>(g_next.load()), &old);
        g_slot = 0;
        // Keep g_next/g_dq_next live: decoder threads may still be inside a hook and
        // call them after the import slot is restored (upstream leaves them set too).
    }
    if (g_dq_slot) {
        uint64_t old = 0;
        (void)patch_slot(g_dq_slot, reinterpret_cast<uint64_t>(g_dq_next.load()), &old);
        g_dq_slot = 0;
    }
    {
        std::lock_guard<std::mutex> lk(g_st_mu);
        g_pending.clear();
        g_pending_count.store(0, std::memory_order_release);
        g_streams.clear();
        g_holds.clear();
        g_hold_count = 0;
        g_cur_key = 0;
        g_next_key = 0;
        g_cur_h = nullptr;
        g_cur_last_us = 0;
        g_cur_tail = false;
        g_cur_cursor = 0;
        g_cur_cursor_set = false;
        g_parked = {};
        g_show_crcs.clear();
        g_show_item = 0;
        g_index.clear();
        g_dj_index.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_ring_mu);
        std::fill(g_ring.begin(), g_ring.end(), 0.0f);
        g_written = 0;
        g_flush_at = 0;
        g_hand_cursor = 0;
        g_hand_ms = 0;
        g_hand_depth = 0;
        g_in_rate = 0;
        g_in_pos = 1.0;
        g_work.clear();
    }
    g_last_heard = 0;
    g_replaced = 0;
    g_missed = 0;
    g_unmatched = 0;
    g_custom_len = 0.0f;
    for (auto& length : g_station_len) length = 0.0f;
    g_custom_song_ms = 0;
    g_custom_playing = false;
    g_dj_muted = 0;
    g_custom_left = -1.0f;
    g_custom_left_ms = 0;
    g_custom_change_ms = 0;
    g_live = false;
    g_switch_until = 0;
    g_quiet_until = 0;
    g_refill_note_ms = 0;
    g_refills = 0;
}

bool game_audio_installed() { return g_slot != 0; }

size_t game_audio_station_count() { return kStations; }
uint32_t game_audio_station_hash(size_t i) { return i < kStations ? kStationHashes[i] : 0; }

void game_audio_set_long_show(uint32_t station_hash)
{
    std::vector<uint32_t> crcs;
    uint32_t item = 0;
    for (size_t st = 0; st < kStations && station_hash; ++st) {
        if (kStationHashes[st] != station_hash) continue;
        for (size_t i = 0; i < kItems; ++i)   // the station's longest recording: its show
            if (kCatalog[i].station == st && (!item || kCatalog[i].seconds > kCatalog[item - 1].seconds)) item = (uint32_t)i + 1;
    }
    if (item)
        for (const auto& kv : g_index)
            if (kv.second == item) crcs.push_back((uint32_t)(kv.first >> 32));
    std::sort(crcs.begin(), crcs.end());
    crcs.erase(std::unique(crcs.begin(), crcs.end()), crcs.end());
    const size_t n = crcs.size();
    {
        std::lock_guard<std::mutex> lk(g_st_mu);
        g_show_crcs.swap(crcs);
        g_show_item = item;
    }
    if (g_log && station_hash) {
        if (item) g_log("game-sound: long show: Custom's hidden track is a %.0f-minute show; its next start is known by %zu packet fingerprints",
                        kCatalog[item - 1].seconds / 60.0, n);
        else g_log("game-sound: long show: station %08X has no show in the index", station_hash);
    }
}

void game_audio_set_custom_left(float seconds)
{
    g_custom_left = seconds;
    g_custom_left_ms = platform::ticks();
}

void game_audio_set_lengths(float custom, const float* stations, size_t n)
{
    if (std::fabs(custom - g_custom_len.load()) > 0.05f) g_custom_song_ms = g_custom_change_ms = platform::ticks();
    g_custom_len = custom;
    for (size_t i = 0; i < kStations; ++i) g_station_len[i] = i < n ? stations[i] : 0.0f;
}

void game_audio_set_custom_lengths(float custom, const float* extra, size_t n)
{
    g_custom_len = custom;
    const size_t count = std::min(n, kMaxCustomFeeds);
    for (size_t i = 0; i < kMaxCustomFeeds; ++i)
        g_extra_len[i] = i < count && extra ? extra[i] : 0.0f;
    g_extra_count.store(count, std::memory_order_relaxed);
}

std::atomic<float> g_feed_boost{1.0f};

// Club lights and dancers follow the beat and the calm/wild parts of what is written into the ring
// (beat_track.hpp / song_part.hpp, PR #146). Fed while the 48 kHz samples are produced.
BeatTracker g_beat;
PartFinder g_part;

void game_feed_set_boost_db(float db) { g_feed_boost = std::pow(10.0f, std::clamp(db, -12.0f, 18.0f) / 20.0f); }

// Limiter for music_boost: rides the volume instead of bending the wave. When a boosted peak would pass
// kCeiling the gain drops at once just enough, then comes back up over about a quarter second. (1.3.3
// bent every sample above 0.8 instead: with +6 dB that squashed loud songs' bass up to 30% of the time,
// which sounded "bass boosted".) Same gain on both channels, so the stereo picture stays put.
constexpr float kCeiling = 0.95f;
float g_lim_gain = 1.0f;                                   // under g_ring_mu
const float kLimRelease = 1.0f - std::exp(-1.0f / (0.25f * 48000.0f));

void game_feed_push(const int16_t* in, size_t frames, unsigned rate, float gain)
{
    if (!g_on.load() || !rate || !frames) return;
    std::lock_guard<std::mutex> lk(g_ring_mu);
    if (rate != g_in_rate) {
        g_in_rate = rate;
        // Keep the resampler tail across a track with another sample rate: resetting
        // it to zeros here added a short gap at 48 kHz <-> 44.1 kHz song changes.
        if (g_work.empty()) {
            g_in_pos = 1.0;
            g_work.assign(3 * 2, 0.0f);
        }
    }
    const float k = gain / 32768.0f;
    const float boost = g_feed_boost.load();
    const size_t old = g_work.size() / 2;
    g_work.resize((old + frames) * 2);
    for (size_t i = 0; i < frames * 2; ++i) g_work[old * 2 + i] = in[i] * k;
    const size_t total = g_work.size() / 2;
    const double step = (double)rate / kRate;
    // Cubic (Catmull-Rom) resampling to 48 kHz.
    while (g_in_pos + 2.0 < (double)total) {
        const size_t i = (size_t)g_in_pos;
        const float t = (float)(g_in_pos - (double)i);
        const size_t w = (size_t)(g_written % kRing) * 2;
        float out[2];
        for (int c = 0; c < 2; ++c) {
            const float y0 = g_work[(i - 1) * 2 + c], y1 = g_work[i * 2 + c], y2 = g_work[(i + 1) * 2 + c],
                        y3 = g_work[(i + 2) * 2 + c];
            const float a = -0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3;
            const float b = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
            const float d = -0.5f * y0 + 0.5f * y2;
            out[c] = (((a * t + b) * t + d) * t + y1) * boost;
        }
        const float peak = (std::max)(std::fabs(out[0]), std::fabs(out[1]));
        const float want = peak > kCeiling ? kCeiling / peak : 1.0f;
        g_lim_gain = want < g_lim_gain ? want : g_lim_gain + (want - g_lim_gain) * kLimRelease;
        for (int c = 0; c < 2; ++c) g_ring[w + c] = std::clamp(out[c] * g_lim_gain, -1.0f, 1.0f);
        g_beat.sample(g_ring[w], g_ring[w + 1]);
        g_part.sample(g_ring[w], g_ring[w + 1]);
        ++g_written;
        g_in_pos += step;
    }
    // Keep the last 3 input frames for the next call.
    const size_t keep_from = total - 3;
    g_work.erase(g_work.begin(), g_work.begin() + keep_from * 2);
    g_in_pos -= (double)keep_from;
}

void game_audio_set_custom_playing(bool on) { g_custom_playing = on; }

void game_feed_set_live(bool on)
{
    if (g_live.exchange(on) == on) return;
    // Switched between a live source and the others: streams take their place again at the new lead.
    std::lock_guard<std::mutex> lk(g_st_mu);
    for (auto& kv : g_streams) kv.second.cursor_set = false;
}

float game_feed_ahead()
{
    // Lock order as in the packet hook: streams, then the ring.
    std::lock_guard<std::mutex> sl(g_st_mu);
    std::lock_guard<std::mutex> rl(g_ring_mu);
    const unsigned long long now = platform::ticks();
    const Stream* s = nullptr;
    for (const auto& kv : g_streams)
        if (kv.second.custom && kv.second.cursor_set && now - kv.second.last_ms < 500 && (!s || kv.second.last_ms > s->last_ms)) s = &kv.second;
    if (!s) return 1.0f;
    const uint64_t at = s->cursor < g_flush_at ? g_flush_at : s->cursor;
    const auto level = [&](uint64_t from, uint64_t to) {
        double sum = 0.0;
        uint32_t n = 0;
        for (uint64_t k = from; k < to; k += 8, ++n)
            if (k < g_written) { const float v = g_ring[(size_t)(k % kRing) * 2]; sum += v * v; }
        return n ? std::sqrt(sum / n) : 0.0;
    };
    // What the game has read and not played yet is lost with the old stream, so it has to be quiet as well.
    const uint64_t from = at > kRate * 15 / 100 ? at - kRate * 15 / 100 : 0;
    const double before = level(from > 3 * kRate ? from - 3 * kRate : 0, from);
    return before < 0.001 ? 0.0f : (float)(level(from, at + kRate * 12 / 100) / before);
}

void game_audio_song_sent() { g_switch_until = platform::ticks() + 600; }

void game_feed_flush()
{
    std::lock_guard<std::mutex> lk(g_ring_mu);
    g_flush_at = g_written;
    g_beat.restart();
    g_quiet_until = platform::ticks() + 4000;
}

void game_feed_new_song()
{
    std::lock_guard<std::mutex> lk(g_ring_mu);
    if (g_written - g_flush_at > kRate * 2) g_beat.restart();
}

// Where the game is hearing the music now: the last decoded packet's cursor plus the real time since
// it was dequeued (a packet holds ~20 ms; the beat is only needed to within one beat's phase).
static double heard_frame_locked()
{
    const unsigned long long now = platform::ticks();
    if (g_hand_ms && now - g_hand_ms < 500 && g_hand_cursor <= g_written) {
        const double ahead = double(now - g_hand_ms) * (double(kRate) / 1000.0);
        return std::min(double(g_written), double(g_hand_cursor) + ahead);
    }
    return double(g_written);
}

long long game_feed_depth()
{
    // Lock order as in the packet hook: streams, then the ring.
    std::lock_guard<std::mutex> sl(g_st_mu);
    std::lock_guard<std::mutex> rl(g_ring_mu);
    const unsigned long long now = platform::ticks();
    long long best = -1;
    for (const auto& kv : g_streams) {
        const Stream& s = kv.second;
        if ((!s.custom && !s.next) || !s.cursor_set || now - s.last_ms > 500) continue;
        const uint64_t from = s.cursor < g_flush_at ? g_flush_at : s.cursor;
        const long long d = g_written > from ? (long long)(g_written - from) : 0;
        if (best < 0 || d < best) best = d;
    }
    return best;
}

long long game_feed_hand_depth()
{
    std::lock_guard<std::mutex> rl(g_ring_mu);
    if (!g_hand_ms || platform::ticks() - g_hand_ms >= kHandKeepMs || g_hand_cursor > g_written) return -1;
    const uint64_t from = g_hand_cursor < g_flush_at ? g_flush_at : g_hand_cursor;
    return g_written > from ? (long long)(g_written - from) : 0;
}

bool game_feed_begin_parked(unsigned* depth_frames)
{
    std::lock_guard<std::mutex> lk(g_ring_mu);
    if (g_parked.active || !g_written) return false;
    const unsigned long long now = platform::ticks();
    uint64_t cursor = 0;
    if (g_hand_ms && now - g_hand_ms <= 1500 && g_hand_cursor <= g_written &&
        g_written - g_hand_cursor <= kRate * 4) {
        cursor = std::max(g_hand_cursor, g_flush_at);
    } else {
        const uint64_t lead = kRate / 5;
        cursor = g_written > lead ? g_written - lead : g_flush_at;
        if (cursor < g_flush_at) cursor = g_flush_at;
    }
    if (cursor >= g_written) return false;
    g_parked.active = true;
    g_parked.cursor = cursor;
    if (depth_frames) *depth_frames = static_cast<unsigned>(g_written - cursor);
    return true;
}

size_t game_feed_read_parked(float* stereo, size_t frames)
{
    if (!stereo || !frames) return 0;
    std::lock_guard<std::mutex> lk(g_ring_mu);
    if (!g_parked.active) return 0;
    if (g_parked.cursor < g_flush_at) g_parked.cursor = g_flush_at;
    if (g_parked.cursor > g_written) g_parked.cursor = g_written;
    uint64_t available = g_written - g_parked.cursor;
    if (available > kRing) {
        g_parked.cursor = g_written - kRing / 2;
        available = kRing / 2;
    }
    const size_t n = static_cast<size_t>(std::min<uint64_t>(frames, available));
    for (size_t i = 0; i < n; ++i) {
        const size_t k = static_cast<size_t>((g_parked.cursor + i) % kRing) * 2;
        stereo[i * 2] = g_ring[k];
        stereo[i * 2 + 1] = g_ring[k + 1];
    }
    g_parked.cursor += n;
    return n;
}

void game_feed_end_parked(bool resume)
{
    std::lock_guard<std::mutex> lk(g_ring_mu);
    if (!g_parked.active) return;
    if (resume) {
        g_flush_at = std::min(g_parked.cursor, g_written);
        g_quiet_until = platform::ticks() + 4000;
    } else {
        g_flush_at = g_written;
    }
    g_parked = {};
}

bool game_audio_custom_heard(unsigned ms)
{
    const unsigned long long t = g_last_heard.load();
    return t && platform::ticks() - t < ms;
}

extern "C" int game_feed_beat_now(float* bpm, float* next, int* bar)
{
    double at = 0.0;
    {
        std::lock_guard<std::mutex> lk(g_ring_mu);
        at = heard_frame_locked();
    }
    const Beat b = g_beat.at(at);
    if (!b.ok) return 0;
    if (bpm) *bpm = b.bpm;
    if (next) *next = b.next;
    if (bar) *bar = b.bar;
    return 1;
}

extern "C" int game_feed_part_now()
{
    return g_part.part();
}

void game_audio_stats(long long* replaced, long long* missed)
{
    *replaced = g_replaced.load();
    *missed = g_missed.load();
}

} // namespace fm
