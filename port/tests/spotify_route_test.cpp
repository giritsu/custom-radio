#include "../src/spotify_route.hpp"
#include "../src/parked_volume.hpp"
#include "../src/vehicle_music.hpp"
#include <cassert>
#include <cstdio>
#include <cmath>
using R = fm::SpotifyRoute;

static void test_exit_handoff() {
    ExitGesture gesture;
    fm::SpotifyHandoff handoff;
    auto last = R::native;
    auto step = [&](uint64_t now, bool tap, bool seated, bool was_custom) {
        const bool keep = gesture.update(now, tap, seated, false, was_custom, true);
        const auto route = R::choose(true, true, seated, seated && keep, false,
                                     !seated && keep, false, false)
                               .during_exit(last, gesture.secondBy != 0);
        last = keep ? route.kind : R::idle;
        return handoff.update(now, route.force_direct(), keep, false, now - 80, false);
    };
    using H = fm::SpotifyHandoff;
    // Power goes off before the player leaves the seat. A single tap
    // must never start the parked speaker, even briefly.
    assert(step(1000, true, true, true) == H::idle);
    assert(step(1200, false, false, false) == H::idle);
    assert(step(1550, false, false, false) == H::idle);
    assert(step(1551, false, false, false) == H::idle && last == R::idle);

    // A second tap still works on foot at the 550 ms boundary.
    last = R::native;
    assert(step(2000, true, true, true) == H::idle);
    assert(step(2550, true, false, false) == H::start);
    const auto local = R{R::bridge};
    assert(local.during_exit(R::native, false).force_direct());
    assert(local.during_exit(R::bridge, true).force_direct());
    assert(R{R::direct}.during_exit(R::native, true).kind == R::direct);
    assert(R{R::fallback}.during_exit(R::native, true).kind == R::fallback);
}

int main() {
    test_exit_handoff();
    using T = fm::SpotifyParkingTimer;
    T timer;
    assert(T::retain(false,false,true,true,false,false));
    assert(!T::retain(false,false,false,true,false,false));
    assert(!T::retain(false,false,true,true,false,true));
    assert(!T::retain(true,false,true,true,false,false));
    assert(!T::retain(false,true,true,true,false,false));
    assert(!T::retain(false,false,true,false,false,false));
    assert(timer.update(90000,false,true,60)==1 && !timer.armed);
    assert(timer.update(100000,true,true,60)==1 && timer.armed);
    assert(timer.update(130000,true,true,60)==1);
    timer.update(130000,true,false,60);
    timer.update(190000,true,true,60);
    assert(timer.update(219750,true,true,60)==.5f);
    assert(timer.update(220000,true,true,60)==0);
    assert(timer.update(220001,false,true,60)==1 && !timer.armed);
    assert(timer.update(221000,true,true,60)==1 && timer.elapsed==0);
    assert(timer.update(222000,true,true,73)==1 && timer.elapsed==0);
    assert(timer.update(295000,true,true,73)==0);
    assert(timer.update(296000,true,true,0)==1 && !timer.armed);
    std::puts("PASS seat-only, native, parked timer, pause, new exit, custom duration and disable");
    // A powered native station is mandatory before lowering the desktop session.
    assert(R::choose(false,true,true,true,false,false,false,false).kind == R::idle);
    assert(R::choose(true,false,true,true,true,false,false,false).kind == R::direct);
    assert(R::choose(true,true,true,true,false,false,false,false).force_direct());
    assert(R::choose(true,true,true,true,true,false,false,false).kind == R::native);
    assert(R::choose(true,true,true,true,true,false,false,true).kind == R::fallback);
    assert(!R::choose(true,true,true,true,true,false,false,true).force_direct());
    assert(R::choose(true,true,false,false,false,true,true,false).kind == R::native);
    assert(R::choose(true,true,false,false,false,true,false,false).force_direct());
    assert(R::choose(true,true,false,false,false,false,false,false).kind == R::native);
    std::puts("PASS game radio, virtual entry, powered-off exit, capture failure, speaker, unrelated sources");
    using H = fm::SpotifyHandoff;
    H h;
    assert(h.update(501000,false,true,false,500995,true)==H::idle);  // long drive
    assert(h.update(501020,true,true,false,501005,true)==H::start);
    assert(h.update(501060,true,true,true,501055,false)==H::keep);
    assert(h.update(561060,true,true,true,561055,false)==H::keep);  // no reader for a minute
    assert(h.update(561080,false,true,true,561070,true)==H::keep); // old read
    assert(h.update(561100,true,true,true,561090,true)==H::keep);  // flicker
    assert(h.update(562010,false,true,true,562000,false)==H::keep);
    assert(h.update(562150,false,true,true,562140,false)==H::keep);
    assert(h.update(562190,false,true,true,562180,true)==H::resume);
    assert(h.update(562205,true,true,false,562190,true)==H::start); // rapid second exit
    assert(h.update(562220,true,false,true,562200,true)==H::stop);  // pause, switch or device loss
    assert(h.update(562240,true,true,false,562230,true)==H::idle); // no repeated takeover
    assert(h.update(562260,false,false,false,0,false)==H::idle);
    assert(h.update(562280,true,true,false,555000,false)==H::idle); // stale capture
    assert(h.update(562300,true,true,false,562290,true)==H::idle);
    assert(h.update(562310,false,false,false,0,false)==H::idle);
    assert(h.update(562320,true,false,false,562310,true)==H::idle); // no existing native feed
    std::puts("PASS buffered exit, flicker, fresh return, second exit, pause, failure, stale signal");
    using Power=fm::SpotifyPower;
    for(int flags=0;flags<32;flags++) {
        const bool game=flags&1, on=flags&2, custom=flags&4, auto_car=flags&8, failed=flags&16;
        const bool seated=Power::selected(true,game,on,custom,auto_car);
        assert(seated==(game&&on&&custom));
        assert(Power::selected(false,game,on,custom,auto_car)==auto_car);
        const auto driving=R::choose(true,game,true,seated,on&&custom,false,false,failed,true);
        assert(!driving.force_direct() && !driving.local_audio());
        assert((driving.kind==R::native)==(seated&&!failed));
        assert(Power::outside(true,on&&custom,auto_car)==(on&&custom));
        assert(Power::outside(false,on&&custom,auto_car)==auto_car);
        const auto parked=R::choose(true,game,false,false,false,true,on&&custom,failed,true);
        assert(!parked.force_direct() && !parked.local_audio());
        assert((parked.kind==R::native)==(seated&&!failed));
        assert(Power::allow_play(true,seated,game,failed)==(seated&&game&&!failed));
        assert(Power::allow_play(false,auto_car,game,failed)==auto_car);
    }
    std::puts("PASS powered Custom only vs. parked fade, no accidental local output in Follow");
    using Cabin=fm::SpotifyCabinStart;
    Cabin start{};
    assert(start.update(10000,true,true,true));
    assert(start.update(10360,true,true,true));
    start.finish();
    assert(!start.update(10370,true,true,true));
    assert(!start.update(14000,false,true,true));
    assert(!start.update(54000,true,true,true));  // shutdown never becomes ignition
    start={}; assert(!start.update(10000,false,true,true));
    assert(!start.update(20000,true,true,true));
    start={}; assert(!start.update(20000,true,false,true)); // parked pause
    start={}; assert(!start.update(20000,true,true,false)); // browser / direct
    start={}; assert(start.update(20000,true,true,true));
    assert(!start.update(22500,true,true,true)); // bounded fallback
    start={}; assert(start.update(20000,true,true,true));
    assert(!start.update(20100,false,true,true)); // fast power-on
    using Level=fm::SpotifySpeakerLevel;
    Level smooth;
    const float leaving=Level::outside(false,.7f,35,1,1,1);
    assert(std::abs(leaving-.455f)<1e-6f);
    assert(Level::outside(false,0,35,1,1,1)==0);
    assert(std::abs(Level::outside(false,.7f,35,1,1,.25f)-.11375f)<1.e-6f);
    for(int k=0;k<1200;k+=5) assert(smooth.follow(leaving,1000+k)==leaving);
    const float first=Level::outside(true,.7f,35,.67f,1.f,1);
    assert(first==.67f && smooth.follow(first,2200)<.459f);
    assert(std::abs(smooth.follow(Level::outside(true,.7f,35,.67f,.65f,1),2210)-.4355f)<1e-6f);
    assert(std::abs(smooth.follow(Level::outside(true,.7f,35,.36f,.65f,1),2220)-.234f)<1e-6f);
    assert(smooth.follow(Level::outside(true,.7f,35,0,.65f,1),2230)==0.f);
    assert(smooth.follow(1.f,4230)<=.031f);
    std::puts("PASS 360ms startup, no parked re-arm, 45.5% first target, smooth door/distance, immediate speech and range stop");
    for(int range : {5,25,35,100}) {
        float last=1.f;
        for(int cm=0; cm<=range*100; ++cm){
            const float d=cm*0.01f;
            const float native=fm::parked_spotify_gain(d,float(range),.7f,true);
            const float direct=fm::parked_spotify_gain(d,float(range),.7f);
            assert(native >= 0.f && native <= last && native <= .7f);
            assert(std::abs(native*(1.5f/(std::max)(1.5f,d))-direct)<1.e-6f);
            last=native;
        }
        assert(last==0.f);
    }
    std::puts("PASS 5/25/35/100 m cutoff and no double distance attenuation");
    VehicleMusic car;
    car.enter(true);
    assert(car.follow(0,false));
    assert(car.follow(7,true));
    assert(!car.follow(15,true));
    assert(!car.follow(7,true));
    ExitGesture exit;
    assert(exit.update(10,true,true,false,true,false));
    assert(exit.update(30,false,false,false,false,false));
    assert(!exit.update(40,false,true,true,false,false));
    std::puts("PASS manual station switch, single tap, re-entry");
}
