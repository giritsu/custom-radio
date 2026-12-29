#include "../src/spotify_dialogue.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>

using namespace fm;

int main()
{
    FadeTimes times{120, 600, 900, 2000};
    assert(hold_after(true, 600, 3000) == 3000);
    assert(hold_after(false, 600, 3000) == 600);
    assert(SpotifyDialogue::choose(true, true, true, 15, 20, 25) == 15);
    assert(SpotifyDialogue::choose(false, true, true, 15, 20, 25) == 20);
    assert(SpotifyDialogue::choose(false, false, true, 15, 20, 25) == 25);
    assert(SpotifyDialogue::choose(false, false, false, 15, 20, 25) == -1);
    assert(SpotifyDialogue::direct(1, 0.8f, 0.25f) == 0.2f);
    assert(SpotifyDialogue::direct(2, 0.8f, 0.25f) == 0.8f);

    SpotifyDialogue d;
    // A speech request fades down over attack, then holds before recovering.
    int level = 25;
    float g = d.mix(true, 0.0, [&] { return level; }, times);
    assert(std::fabs(g - 1.0f) < 1e-5f);
    g = d.mix(true, 0.03, [&] { return level; }, times);
    assert(g < 1.0f && g > 0.25f);
    for (int i = 0; i < 20; ++i) g = d.mix(true, 0.03, [&] { return level; }, times);
    assert(std::fabs(g - 0.25f) < 1e-4f);
    assert(d.low());
    // No speech: kept low during the hold, then recovers during the recovery time.
    level = -1;
    for (int i = 0; i < 10; ++i) g = d.mix(true, 0.03, [&] { return level; }, times);
    assert(std::fabs(g - 0.25f) < 1e-4f);
    for (int i = 0; i < 40; ++i) g = d.mix(true, 0.03, [&] { return level; }, times);
    assert(g > 0.25f && g <= 1.0f);
    for (int i = 0; i < 80; ++i) g = d.mix(true, 0.03, [&] { return level; }, times);
    assert(std::fabs(g - 1.0f) < 1e-4f);
    // Disabled returns unity and resets.
    assert(std::fabs(d.mix(false, 0.03, [&] { return 10; }, times) - 1.0f) < 1e-5f);
    assert(!d.low() && d.requested == -1);
    std::puts("spotify_dialogue_test: ok");
    return 0;
}
