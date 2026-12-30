// Per-app native PipeWire capture for all three desktop providers.
#include "spotify_capture.hpp"
#include "platform/base.hpp"
#include "platform/media_mpris.hpp"
#include "platform/media_pipewire.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace fm {
// radio_engine/game_audio owns the game PCM queue. Declare the existing public seam here rather
// than pulling the game hook implementation into this provider unit.
void game_feed_push(const int16_t* stereo, size_t frames, unsigned rate, float gain);

namespace {

LogFn g_log = nullptr;
std::atomic<bool> g_run{false}, g_on{false};
std::atomic<int> g_target{1};
std::atomic<bool> g_ok[5]{};
std::atomic<bool> g_failed[5]{};
std::atomic<float> g_gain{1.0f}, g_boost{1.0f}, g_apple_boost{1.0f};
std::thread g_thread;

int clamp_target(int target) { return target >= 2 && target <= 4 ? target : 1; }
const char* target_name(int target)
{
    return target == 2 ? "Apple Music" : target == 3 ? "TIDAL" : target == 4 ? "Media app" : "Spotify";
}

struct AutoLevel {
    double level_ms = -1.0;
    double gain = 4.0;

    void reset() { level_ms = -1.0; gain = 4.0; }
    void apply(const float* input, size_t frames, int16_t* output, float boost)
    {
        const size_t count = frames * 2;
        double sum = 0;
        for (size_t i = 0; i < count; ++i) {
            const float value = std::isfinite(input[i]) ? input[i] : 0.0f;
            sum += static_cast<double>(value) * value;
        }
        const double mean_square = count ? sum / count : 0;
        if (mean_square > 1e-6) {
            const double a = std::min(1.0, frames / (48000.0 * 4.0));
            level_ms = level_ms < 0 ? mean_square : level_ms + (mean_square - level_ms) * a;
            const double wanted = std::clamp(0.16 / std::sqrt(level_ms), 0.5, 16.0);
            gain += (wanted - gain) * std::min(1.0, frames / (48000.0 * 1.5));
        }
        const float scale = static_cast<float>(gain) * boost;
        for (size_t i = 0; i < count; ++i) {
            float value = std::isfinite(input[i]) ? input[i] * scale : 0.0f;
            const float magnitude = std::fabs(value);
            if (magnitude > 0.8f) value = std::copysign(0.8f + 0.2f * std::tanh((magnitude - 0.8f) / 0.2f), value);
            output[i] = static_cast<int16_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
        }
    }
};

void run()
{
    std::unique_ptr<platform::MediaPipeWire> pipe = std::make_unique<platform::MediaPipeWire>();
    try { pipe->start(); }
    catch (const std::exception& error) {
        if (g_log) g_log("media: per-app PipeWire capture unavailable: %s", error.what());
        for (int target = 1; target <= 4; ++target) g_failed[target] = true;
        pipe.reset();
    }

    // Keep the private capture route briefly after capture stops so buffered samples from
    // MPRIS Pause drain into the virtual sink (which we discard) instead of reaching the
    // desktop speakers when the route is restored.
    constexpr uint64_t kReleaseHoldMs = 600;
    int current_target = 0;
    bool announced = false;
    uint64_t waiting_since = 0, release_at = 0;
    uint32_t held_pid = 0;
    AutoLevel level;
    std::vector<float> input(4800 * 2);
    std::vector<int16_t> pcm(4800 * 2);
    while (g_run.load(std::memory_order_relaxed)) {
        const bool on = g_on.load(std::memory_order_relaxed);
        const int target = clamp_target(g_target.load());
        if (target != current_target) {
            if (pipe && current_target) pipe->service(0, false);
            if (current_target) g_ok[current_target] = false;
            current_target = target;
            g_ok[target] = false;
            if (pipe) g_failed[target] = false;
            announced = false;
            waiting_since = 0;
            release_at = 0;
            held_pid = 0;
            level.reset();
        }
        if (!pipe) {
            platform::sleep_ms(50);
            continue;
        }
        if (on) release_at = 0;   // capture resumed before the hold ended: keep the private route
        else if (!release_at && held_pid) release_at = platform::ticks() + kReleaseHoldMs;
        const bool releasing = !on && release_at != 0;
        if (releasing && platform::ticks() >= release_at) {
            release_at = 0;
            held_pid = 0;
            try { pipe->service(0, false); } catch (...) {}
            pipe->discard();
            platform::sleep_ms(10);
            continue;
        }
        const uint32_t pid = on ? platform::media_selected_pid(target) : held_pid;
        if (on && pid) held_pid = pid;
        platform::MediaCaptureStatus status;
        try { status = pipe->service(pid, (on || releasing) && pid != 0); }
        catch (const std::exception& error) {
            status.failed = true;
            status.message = error.what();
        }
        g_ok[target] = status.ready;
        if (status.failed) {
            if (!g_failed[target].exchange(true) && g_log) g_log("media: can't record %s: %s; it plays directly", target_name(target), status.message.c_str());
            try { pipe->service(0, false); } catch (...) {}
            pipe->discard();
            release_at = 0;
            held_pid = 0;
            platform::sleep_ms(50);
            continue;
        }
        if (!on || !status.ready) {
            pipe->discard();
            if (releasing) {
                platform::sleep_ms(10);
                continue;
            }
            waiting_since = status.routed && on ? (waiting_since ? waiting_since : platform::ticks()) : 0;
            // A stream that cannot be made private after eight seconds must not leave the user with silence.
            if (waiting_since && platform::ticks() - waiting_since > 8000) {
                g_ok[target] = false;
                if (!g_failed[target].exchange(true) && g_log) g_log("media: %s routing did not become exclusive; it plays directly", target_name(target));
                // Immediately release our private PipeWire route so desktop speakers resume.
                try { pipe->service(0, false); } catch (...) {}
                waiting_since = 0;
                held_pid = 0;
            }
            platform::sleep_ms(10);
            continue;
        }
        waiting_since = 0;
        if (releasing) {
            // Drain any samples still arriving from the paused app into the private sink's
            // discarded ring: never push them into the game feed or refresh the heard timestamp.
            pipe->discard();
            platform::sleep_ms(10);
            continue;
        }
        if (!announced && g_log) {
            announced = true;
            g_log("media: %s's sound goes through the game (private PipeWire capture)", target_name(target));
        }
        size_t frames = 0;
        while ((frames = pipe->read(input.data(), input.size() / 2)) != 0) {
            level.apply(input.data(), frames, pcm.data(),
                        target == 2 ? g_apple_boost.load() : target == 4 ? 1.0f : g_boost.load());
            game_feed_push(pcm.data(), frames, 48000, g_gain.load());
        }
        platform::sleep_ms(5);
    }
    if (pipe) {
        try { pipe->service(0, false); } catch (...) {}
        pipe->discard();
    }
}

} // namespace

void spotcap_start(LogFn log)
{
    if (g_run.exchange(true)) return;
    g_log = log;
    g_thread = std::thread(run);
}

void spotcap_stop()
{
    if (!g_run.exchange(false)) return;
    if (g_thread.joinable()) g_thread.join();
}

void spotcap_set(bool on, float gain, int target)
{
    if (on) g_target = clamp_target(target);
    g_on = on;
    g_gain = gain;
}

bool spotcap_ok(int target) { return g_ok[clamp_target(target)].load(std::memory_order_relaxed); }
void spotcap_set_boost_db(float db) { g_boost = std::pow(10.0f, std::clamp(db, -12.0f, 18.0f) / 20.0f); }
void spotcap_set_apple_boost_db(float db) { g_apple_boost = std::pow(10.0f, std::clamp(db, -12.0f, 18.0f) / 20.0f); }
bool spotcap_failed(int target) { return g_failed[clamp_target(target)].load(std::memory_order_relaxed); }

} // namespace fm
