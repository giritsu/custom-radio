#include "../src/vehicle_music.hpp"
#include <cassert>

static void test_double_tap() {
    ExitGesture e;
    // A single held Y supplies one edge. Bridge the grace period, then stop.
    assert(e.update(100, true, true, true, true, true) && !e.playing);
    assert(e.update(350, false, true, false, false, true) && !e.playing);
    assert(e.update(650, false, false, false, false, true) && !e.playing);
    assert(!e.update(651, false, false, false, false, true));
    assert(!e.update(660, true, false, false, false, true));
    // No single-tap fallback on a normal exit. A random Y on foot cannot start playback.
    assert(!e.update(800, false, true, true, true, true));
    assert(!e.update(900, false, false, false, true, true));
    assert(!e.update(990, true, false, false, false, true));

    // Last valid millisecond counts even when the player has already got out.
    assert(e.update(1000, true, true, true, true, true));
    assert(e.update(1400, false, false, false, false, true) && !e.playing);
    assert(e.update(1550, true, false, false, false, true) && e.playing);
    assert(e.update(6000, false, false, false, false, true) && e.playing);
    assert(!e.update(6100, false, true, true, true, true) && !e.playing);

    // The second edge can also arrive before a lengthy exit animation finishes.
    assert(e.update(7000, true, true, false, true, true));
    assert(e.update(7200, true, true, false, false, true) && !e.playing);
    assert(e.update(10199, false, true, false, false, true));
    assert(e.update(10200, false, false, false, false, true) && e.playing);
    assert(e.update(11000, true, true, true, true, true));
    assert(e.update(11200, true, true, false, true, true));
    assert(!e.update(14201, false, false, false, false, true));

    // A different car or mode cannot inherit a previous press.
    assert(e.update(15000, true, true, true, true, true));
    assert(e.update(15100, true, true, true, true, true) && !e.playing);
    assert(!e.update(15700, false, false, false, false, true));
    assert(e.update(16000, true, true, true, true, true));
    assert(!e.update(16100, false, false, false, false, false));
    assert(e.update(17000, true, true, true, true, false));
    assert(!e.update(17100, false, false, false, false, true));

    // Like the tick handler, cancel only on a real switch away from Custom.
    constexpr uint32_t custom = 44;
    assert(!ExitGesture::tuned_away(true, true, true, 9, custom)); // virtual Spotify
    assert(!ExitGesture::tuned_away(true, false, true, custom, custom));
    assert(!ExitGesture::tuned_away(true, false, true, 0, custom));
    assert(!ExitGesture::tuned_away(true, false, true, 0xffffffffu, custom));
    assert(!ExitGesture::tuned_away(true, false, false, 9, custom));
    assert(!ExitGesture::tuned_away(false, false, true, 9, custom));
    assert(e.update(18000, true, true, true, true, true));
    if (ExitGesture::tuned_away(true, false, true, 9, custom)) e = {};
    assert(!e.update(18200, true, false, false, false, true));
}

int main(){
 test_double_tap();
 ExitGesture e;
 // A single press is enough, including when radio state drops during the animation.
 assert(e.update(100,true,true,true,true));
 assert(e.update(651,false,false,false,false) && e.playing);
 assert(e.update(6000,false,false,false,false) && e.playing);
 assert(!e.update(6100,false,true,true,true) && !e.playing);
 // Wrong source / unrelated key / no eligible car must not arm playback.
 assert(!e.update(6200,true,true,false,false));
 assert(!e.update(6500,false,false,false,false));
 assert(!e.update(7000,true,false,false,false));
 // Cancellation, second tap, normal departure with last-frame eligibility.
 e.update(9000,true,true,true,true);
 assert(!e.update(13000,false,false,false,false));
 e.update(15000,true,true,true,true);
 e.update(15250,true,true,false,true);
 assert(e.update(16000,false,false,false,false) && e.playing);
 e = {};
 assert(e.update(17000,false,false,false,true) && e.playing);
 e = {};
 assert(!e.update(18000,false,false,false,false));
 VehicleMusic v;
 v.enter(false);assert(!v.follow(9,true));
 v.enter(true);assert(v.follow(0,false));assert(v.follow(0xffffffff,true));
 assert(v.follow(10,true));assert(v.follow(10,true));
 assert(!v.follow(20,true));assert(!v.follow(10,true));
 v.enter(true);assert(v.follow(20,true));assert(!v.follow(20,false));
 v.enter(false);assert(!v.follow(20,true));
 v.enter(true);assert(v.follow(30,true));
}
