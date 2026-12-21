#include <bits/stdc++.h>
#define private public // focused harness: initialize start()-owned track slots without an audio worker
#include "../src/input_router.hpp"
#undef private

#include <iostream>
#include <new>

namespace fm {
Config g_cfg;
RadioEngine g_engine;
namespace test {
extern int next_calls, previous_calls, shuffle_calls, seek_ms, repeat_calls;
extern bool last_shuffle, provider_repeat;
}
}

namespace {
int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL line " << __LINE__ << ": " #expr "\n"; ++failures; } } while (0)
using fm::input::Context;
using fm::input::Frame;

void reset()
{
    fm::g_engine.stop();
    fm::g_engine.~RadioEngine();
    new (&fm::g_engine) fm::RadioEngine;
    fm::g_engine.yt_.assign(fm::RadioEngine::kMaxStations, {});
    fm::g_engine.stations_.reserve(fm::RadioEngine::kMaxStations);
    fm::g_cfg = {};
    fm::g_engine.add_station({L"Media", "", false, 1});
    fm::g_engine.add_station({L"Second", "stream", false, 0});
    fm::g_engine.add_station({L"Third", "", false, 0});
    fm::test::next_calls = fm::test::previous_calls = fm::test::shuffle_calls = fm::test::seek_ms = fm::test::repeat_calls = 0;
    fm::test::provider_repeat = false;
}

Frame make(std::uint64_t now)
{
    Frame frame;
    frame.now_ms = now;
    return frame;
}
Context context()
{
    Context value;
    value.focused = true;
    value.custom_selected = true;
    value.custom_active = true;
    return value;
}
void key(Frame& frame, int vk) { frame.keys[static_cast<size_t>(vk)] = 0x80; }
} // namespace

int main()
{
    using namespace fm;
    reset();
    input::ControlRouter router;
    auto game = context();
    g_cfg.key_next = 'J';
    g_cfg.key_prev = 'L';

    // Prime the focus gate: an edge arriving from an unfocused/menu frame is
    // consumed once without triggering playback.
    CHECK(!router.tick(make(0), game).source_changed);
    auto frame = make(1);
    key(frame, 'J');
    auto effects = router.tick(frame, game);
    CHECK(effects.source_changed && g_engine.station_index() == 1); // key_next_source from Config
    frame = make(2);
    router.tick(frame, game);
    key(frame, 'L');
    frame.now_ms = 3;
    effects = router.tick(frame, game);
    CHECK(effects.source_changed && g_engine.station_index() == 0); // key_prev_source from Config

    // Next/previous and repeat/shuffle reach the real engine (external media
    // commands stop at the declared provider boundary probes).
    frame = make(4);
    router.tick(frame, game);
    key(frame, g_cfg.key_next_track);
    frame.now_ms = 5;
    CHECK(router.tick(frame, game).track_changed && test::next_calls == 1);
    frame = make(6);
    router.tick(frame, game);
    key(frame, g_cfg.key_prev_track);
    frame.now_ms = 7;
    CHECK(router.tick(frame, game).track_changed && test::previous_calls == 1);
    frame = make(8);
    router.tick(frame, game);
    g_cfg.key_shuffle = 'K';
    key(frame, 'K');
    CHECK(router.tick(frame, game).shuffle_changed && !g_cfg.shuffle && test::shuffle_calls == 1 && !test::last_shuffle);
    frame = make(9);
    router.tick(frame, game);
    g_cfg.key_repeat = 'R';
    key(frame, 'R');
    CHECK(router.tick(frame, game).repeat_changed && test::provider_repeat && test::repeat_calls == 1);
    frame = make(10);
    router.tick(frame, game);
    g_engine.select_station(2);
    key(frame, 'R');
    CHECK(router.tick(frame, game).repeat_changed && g_engine.repeat());

    // Keyboard volume is edge-triggered, not repeated while held.
    g_engine.change_volume(50 - g_engine.volume());
    frame = make(10);
    router.tick(frame, game);
    key(frame, g_cfg.key_vol_up);
    effects = router.tick(frame, game);
    CHECK(effects.volume_changed && g_engine.volume() == 55);
    frame.now_ms = 1000;
    CHECK(!router.tick(frame, game).volume_changed && g_engine.volume() == 55);
    frame = make(1001);
    router.tick(frame, game);

    // Full/light analog seek, repeat while held and the default D-pad song tap.
    g_engine.select_station(0);
    g_cfg.scrub_step = 7;
    game.playback = input::PlaybackContext::wheel;
    frame.right_trigger = 255;
    effects = router.tick(frame, game);
    CHECK(effects.seek_ms == 7000 && test::seek_ms == 7000);
    frame.now_ms = 1250;
    CHECK(router.tick(frame, game).seek_ms == 0);
    frame.now_ms = 1251;
    CHECK(router.tick(frame, game).seek_ms == 7000 && test::seek_ms == 14000);
    frame.right_trigger = 0;
    frame.pad = XI_DPAD_UP;
    frame.now_ms = 1254;
    CHECK(router.tick(frame, game).track_changed && test::next_calls == 2);

    // Extra shoulders disambiguate chords; the held source action fires once,
    // and its shared song tap does not also fire on release.
    frame = make(1400);
    frame.pad = 0;
    router.tick(frame, game);
    g_cfg.pad_wheel_hold_next_source = XI_START;
    frame.pad = XI_START | XI_LEFT_SHOULDER;
    effects = router.tick(frame, game);
    CHECK(!effects.source_changed);
    frame.pad = XI_START;
    frame.now_ms = 1401;
    router.tick(frame, game);
    frame.now_ms = 5401;
    effects = router.tick(frame, game);
    CHECK(effects.source_changed && g_engine.station_index() == 1);
    frame = make(5402);
    frame.pad = 0;
    CHECK(!router.tick(frame, game).track_changed);

    // Wheel/speaker volume has the upstream 450/120 ms held repeat cadence.
    reset();
    input::ControlRouter volume_router;
    game = context();
    game.playback = input::PlaybackContext::speaker;
    g_engine.change_volume(50 - g_engine.volume());
    volume_router.tick(make(6000), game);
    frame = make(6001);
    frame.pad = XI_Y;
    effects = volume_router.tick(frame, game);
    CHECK(effects.volume_changed && g_engine.volume() == 55);
    frame.now_ms = 6450;
    CHECK(!volume_router.tick(frame, game).volume_changed && g_engine.volume() == 55);
    frame.now_ms = 6451;
    CHECK(volume_router.tick(frame, game).volume_changed && g_engine.volume() == 60);
    frame.now_ms = 6571;
    CHECK(volume_router.tick(frame, game).volume_changed && g_engine.volume() == 65);
    frame.now_ms = 6572;
    frame.pad = 0;
    volume_router.tick(frame, game);
    frame.pad = XI_A | XI_B;
    g_cfg.pad_pause = XI_A | XI_B;
    effects = volume_router.tick(frame, game);
    CHECK(effects.pause_changed && effects.paused);
    frame = make(6573);
    frame.pad = 0;
    volume_router.tick(frame, game);

    // Built-in station wheel volume is independent of Custom source eligibility.
    reset();
    input::ControlRouter builtin_router;
    game = context();
    game.playback = input::PlaybackContext::wheel;
    game.custom_selected = false;
    builtin_router.tick(make(6800), game);
    frame = make(6801);
    frame.pad = XI_B;
    effects = builtin_router.tick(frame, game);
    CHECK(effects.game_volume_changed && !effects.volume_changed && effects.game_volume == 95);

    // A trigger held before opening remains blocked until release.
    reset();
    input::ControlRouter seek_router;
    game = context();
    game.playback = input::PlaybackContext::wheel;
    frame = make(7000);
    frame.right_trigger = 255;
    seek_router.tick(frame, game); // first allowed frame only arms the gate
    frame.now_ms = 7001;
    CHECK(seek_router.tick(frame, game).seek_ms == 0);
    frame.right_trigger = 0;
    frame.now_ms = 7002;
    seek_router.tick(frame, game);
    frame.right_trigger = 50;
    frame.now_ms = 7003;
    CHECK(seek_router.tick(frame, game).seek_ms == 1000 && test::seek_ms == 1000);

    if (!failures) std::puts("PASS: real RadioEngine next/prev/source/shuffle/repeat/seek/volume routing, J/L aliases, chords, wheel/speaker holds, D-pad, held repeat and gate blocking.");
    return failures ? 1 : 0;
}
