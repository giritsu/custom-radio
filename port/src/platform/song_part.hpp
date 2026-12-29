// song_part.hpp  --  is this part of the song calm, normal or wild?
//
// Each of the game's songs is divided into parts of a type (1 calm, 2 normal, 3 wild). Dancers choose their moves by it
// and a club's lights their show. Your music has no such parts, so they are told apart by loudness: how loud the last
// 2 s were, all of it and the bass alone, against the loudest of the last minutes. No game or Windows code in here, so
// tests/beat_track_test.cpp can run it.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>

namespace fm {

class PartFinder {
public:
    enum { kCalm = 1, kNormal = 2, kWild = 3 };
    // One frame of the station's music (48 kHz), in order.
    void sample(float left, float right)
    {
        const float x = 0.5f * (left + right);
        low1_ += (x - low1_) * 0.0194449f;   // 150 Hz
        low2_ += (low1_ - low2_) * 0.0194449f;
        all_ += x * x;
        bass_ += low2_ * low2_;
        if (++n_ == 4800) step();
    }
    int part() const { return part_.load(std::memory_order_relaxed); }

private:
    void step()   // every 0.1 s
    {
        const float a = all_ / 4800.f, b = bass_ / 4800.f;
        n_ = 0;
        all_ = bass_ = 0.f;
        since_ += 0.1f;
        if (a < 1e-7f) return;   // silence (a pause, between songs): stays as it was
        a_ += (a - a_) * 0.05f;
        b_ += (b - b_) * 0.05f;
        const float da = 10.f * std::log10(a_ + 1e-9f), db = 10.f * std::log10(b_ + 1e-9f);
        top_a_ = std::max(top_a_ - 0.01f, da);   // forgets 6 dB a minute
        top_b_ = std::max(top_b_ - 0.01f, db);
        const float under = 0.5f * (top_a_ - da) + 0.5f * std::min(top_b_ - db, 20.f);
        const int now = part_.load(std::memory_order_relaxed);
        const int want = under < (now == kWild ? 3.5f : 2.5f) ? kWild : under < (now == kCalm ? 7.f : 9.f) ? kNormal : kCalm;
        if (want == now) { wait_ = 0.f; return; }
        if ((wait_ += 0.1f) < 1.f || since_ < 6.f) return;   // no flicker: 1 s sure, and 6 s between changes
        part_.store(want, std::memory_order_relaxed);
        wait_ = since_ = 0.f;
    }
    float low1_ = 0.f, low2_ = 0.f, all_ = 0.f, bass_ = 0.f, a_ = 0.f, b_ = 0.f;
    float top_a_ = -90.f, top_b_ = -90.f, wait_ = 0.f, since_ = 6.f;
    int n_ = 0;
    std::atomic<int> part_{kNormal};
};

}  // namespace fm
