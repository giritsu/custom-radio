// SPDX-License-Identifier: GPL-3.0-or-later
// Ad and news break state machine (#106) without the title.
#include "../src/ad_break.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace fm;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

struct FakeGame {
    bool tuned = true;
    std::uint32_t item = 0x100;
    float length = 30.f;
    float left = 20.f;
    float song_len = 120.f;
    bool heard = false;
    bool hold = false;
    bool songs_only = true;
    int skips = 0;
    std::vector<std::string> logs;

    AdBreakActions actions()
    {
        AdBreakActions a;
        a.tuned = [this] { return tuned; };
        a.item = [this] { return item; };
        a.length = [this] { return length; };
        a.left = [this] { return left; };
        a.skip = [this](float) { ++skips; return true; };
        a.songs_only = [this](bool on) { songs_only = on; };
        a.hold = [this](bool on) { hold = on; };
        a.heard = [this] { return heard; };
        a.log = [this](const std::string& line) { logs.push_back(line); };
        return a;
    }
};

static void success_flow()
{
    FakeGame g;
    AdBreak b(7);
    b.set_actions(g.actions());
    b.set_chance(100);
    b.tick(0.016, true, 99.2, 100.0, 1, true);
    CHECK(b.state() == AdBreak::State::searching);
    CHECK(g.hold);
    CHECK(!g.songs_only);
    CHECK(g.logs.back().find("looking for an advert") != std::string::npos);

    // The scheduler picks a short item first: skipped, then an advert of break length comes up.
    g.item = 0x200;
    g.length = 30.f;
    b.tick(0.02, true, 99.2, 100.0, 1, true);
    CHECK(g.skips == 1);
    CHECK(b.state() == AdBreak::State::searching);
    g.item = 0x300;
    g.length = 60.f;
    b.tick(0.02, true, 99.2, 100.0, 1, true);
    CHECK(b.state() == AdBreak::State::on_air);
    CHECK(g.songs_only);   // put back at once so your music follows the break

    // The break ends when the game moves on to the next item.
    g.item = 0x400;
    b.tick(0.02, true, 0.0, 0.0, 1, true);
    CHECK(b.state() == AdBreak::State::back);
    CHECK(!g.hold);

    g.length = 140.f;   // our next song, at least 100 s
    g.heard = true;
    for (int i = 0; i < 5 && b.state() != AdBreak::State::idle; ++i) b.tick(0.05, true, 0.0, 0.0, 1, true);
    CHECK(b.state() == AdBreak::State::idle);
    CHECK(g.logs.back().find("back to your music") != std::string::npos);
}

static void no_item_found_releases()
{
    FakeGame g;
    AdBreak b(3);
    b.set_actions(g.actions());
    b.set_chance(100);
    b.tick(0.016, true, 99.2, 100.0, 1, true);
    CHECK(b.state() == AdBreak::State::searching);
    for (int i = 0; i < 12 && b.state() == AdBreak::State::searching; ++i)
        b.tick(0.25, true, 99.2, 100.0, 1, true);
    CHECK(b.state() == AdBreak::State::back);
    CHECK(!g.hold);
    CHECK(g.songs_only);
    CHECK(g.logs.back().find("none came up") != std::string::npos);
}

static void leaves_station_or_cancels()
{
    FakeGame g;
    AdBreak b(5);
    b.set_actions(g.actions());
    b.set_chance(100);
    b.tick(0.016, true, 99.2, 100.0, 1, true);
    g.tuned = false;
    b.tick(0.02, true, 99.2, 100.0, 1, true);
    CHECK(b.state() == AdBreak::State::idle);
    CHECK(!g.hold);
    CHECK(g.songs_only);

    // A pending break cancelled when game sound turns off restores everything.
    g.tuned = true;
    b.tick(0.016, true, 99.2, 100.0, 2, true);
    CHECK(b.state() == AdBreak::State::searching);
    b.cancel();
    CHECK(b.state() == AdBreak::State::idle);
    CHECK(!g.hold);
    CHECK(g.songs_only);
}

static void on_air_cancel_releases()
{
    FakeGame g;
    AdBreak b(17);
    b.set_actions(g.actions());
    b.set_chance(100);
    b.tick(0.016, true, 99.2, 100.0, 1, true);
    g.item = 0x300;
    g.length = 60.f;
    b.tick(0.02, true, 99.2, 100.0, 1, true);
    CHECK(b.state() == AdBreak::State::on_air);
    b.cancel();
    CHECK(b.state() == AdBreak::State::idle);
    CHECK(!g.hold);
    CHECK(g.songs_only);
}

static void on_air_times_out()
{
    FakeGame g;
    AdBreak b(13);
    b.set_actions(g.actions());
    b.set_chance(100);
    b.tick(0.016, true, 99.2, 100.0, 1, true);
    g.item = 0x300;
    g.length = 60.f;
    b.tick(0.02, true, 99.2, 100.0, 1, true);
    CHECK(b.state() == AdBreak::State::on_air);
    // Keep the same item hash for longer than any advert/news item can run.
    for (int i = 0; i < 700 && b.state() == AdBreak::State::on_air; ++i)
        b.tick(0.25, true, 0.0, 0.0, 1, true);
    CHECK(b.state() == AdBreak::State::back);
    CHECK(!g.hold);
    CHECK(g.logs.back().find("timed out") != std::string::npos);
    g.length = 140.f;
    g.heard = true;
    for (int i = 0; i < 5 && b.state() != AdBreak::State::idle; ++i) b.tick(0.05, true, 0.0, 0.0, 1, true);
    CHECK(b.state() == AdBreak::State::idle);
}

static void rolls_once_per_song_and_respects_chance()
{
    FakeGame g;
    AdBreak b(11);
    b.set_actions(g.actions());
    b.set_chance(0);
    for (int i = 0; i < 10; ++i) b.tick(0.016, true, 99.5, 100.0, 4, true);
    CHECK(b.state() == AdBreak::State::idle);
    CHECK(!g.hold);

    // One roll per song: a hit on seq 4 is not rolled again for seq 4, but seq 5 rolls.
    b.set_chance(100);
    b.tick(0.016, true, 99.5, 100.0, 4, true);
    CHECK(b.state() == AdBreak::State::searching);
    b.cancel();
    CHECK(b.state() == AdBreak::State::idle);
    b.tick(0.016, true, 99.5, 100.0, 4, true);
    CHECK(b.state() == AdBreak::State::idle);
    b.tick(0.016, true, 99.5, 100.0, 5, true);
    CHECK(b.state() == AdBreak::State::searching);
}

int main()
{
    success_flow();
    no_item_found_releases();
    leaves_station_or_cancels();
    on_air_cancel_releases();
    on_air_times_out();
    rolls_once_per_song_and_respects_chance();
    if (failures) {
        std::fprintf(stderr, "ad break: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("ad break: passed\n");
    return 0;
}
