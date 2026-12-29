// beat_track.hpp  --  finds the beat of any music while it plays.
//
// The game's club lights and dancers follow beat marks stored with each of its songs. Your music has none, so this
// listens to what is written into a station's buffer (game_audio.cpp) and works out the tempo and where the beats
// are. The buffer is a moment ahead of what you hear, so the beats are known before they sound.
//
// How: every 5 ms the loudness of six bands is compared with the moment before; a jump is a hit. A song keeps one
// tempo, so for each tempo from 70 to 146 beats per minute (in steps of 0.1) a running sum tells how well all hits of
// the song so far fall on its beats, half beats and quarter beats. The best one wins, and so does the best place of the
// beat. What was chosen is only given up when something else is clearly better for 3 s. (Tuned on 40 real songs; a
// first version that only looked at the last 8 s jumped about 20 times in a song.) A song above 146 counts as half.
// No game, Windows or sound code in here, so tests/beat_track_test.cpp can play made-up music through it.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace fm {

struct Beat {
    bool ok = false;
    float bpm = 0.f;       // beats per minute
    float next = 0.f;      // seconds until the next beat
    int bar = 1;           // which beat of the bar the last one was, 1-4 (the first of a bar is a guess)
};

class BeatTracker {
public:
    static constexpr double kRate = 48000.0;
    static constexpr int kHop = 240;                          // 5 ms
    static constexpr int kBlock = 100;                        // a look every 0.5 s
    static constexpr int kBands = 6, kSide = 40;              // hits are weighed against 0.2 s on both sides
    static constexpr int kTempos = 761, kHarm = 3;            // 70.0 .. 146.0; the beat, half and quarter beats
    static constexpr double kLowest = 70.0, kStep = 0.1;

    // One frame of the station's music (48 kHz), in order. The buffer's writer calls it.
    void sample(float left, float right)
    {
        const float x = 0.5f * (left + right);
        // Two-pole low-passes at 100, 250, 800, 2500 and 7000 Hz; the bands are what lies between them.
        static constexpr float k[kBands - 1] = {0.0130045f, 0.0321955f, 0.0994257f, 0.2791096f, 0.6000195f};
        float low = 0.f;
        for (int b = 0; b < kBands - 1; ++b) {
            lp1_[b] += (x - lp1_[b]) * k[b];
            lp2_[b] += (lp1_[b] - lp2_[b]) * k[b];
            const float d = lp2_[b] - low;
            low = lp2_[b];
            sum_[b] += d * d;
        }
        sum_[kBands - 1] += (x - low) * (x - low);
        ++frame_;
        if (++in_hop_ == kHop) hop();
    }

    // A new song or a skip: old hits no longer count. The last tempo carries on until the new one is found.
    void restart()
    {
        start_ = double(frame_);
        in_hop_ = 0;
        for (float& s : sum_) s = 0.f;
        hits_.clear();
        gone_ = 0;
        done_ = 0;
        looks_ = 0;
        cur_ = -1;
        weight_ = 0.0;
        std::fill(at_.begin(), at_.end(), std::complex<double>{});
        std::lock_guard<std::mutex> lk(mu_);
        out_.good_until = std::min(out_.good_until, double(frame_) + 10.0 * kRate);
    }

    // Frames written so far (the position at() counts in).
    uint64_t frame() const { return frame_; }

    // The beat at a position of the buffer (what you hear now). Any thread.
    Beat at(double frame) const
    {
        Out o;
        { std::lock_guard<std::mutex> lk(mu_); o = out_; }
        Beat b;
        if (!o.ok || !(frame <= o.good_until) || o.period <= 0.0) return b;
        const double n = std::floor((frame - o.anchor) / o.period);
        const double next = o.anchor + (n + 1.0) * o.period - frame;
        b.ok = true;
        b.bpm = float(60.0 * kRate / o.period);
        b.next = float(std::clamp(next, 0.0, o.period) / kRate);
        const long long k = (long long)n + o.bar;
        b.bar = int(((k % 4) + 4) % 4) + 1;
        return b;
    }

private:
    using Cx = std::complex<double>;
    static constexpr int kPhases = 64;
    static constexpr double kPi = 3.14159265358979323846;
    static constexpr double kHopSeconds = kHop / kRate;
    static constexpr int kTimes[kHarm] = {1, 2, 4};
    static constexpr double kWeight[kHarm] = {1.0, 0.6, 0.3};
    struct Out {
        bool ok = false;
        double anchor = 0.0;       // a beat, in frames
        double period = 0.0;       // frames between beats
        double good_until = 0.0;   // no beat after this unless it is found again
        int bar = 0;               // the anchor's place in the bar, 0-3
    };
    static double beats_per_second(int tempo) { return (kLowest + kStep * tempo) / 60.0; }

    // The turning of every tempo over one block; the same for all stations.
    struct Turns {
        std::vector<std::complex<float>> v = std::vector<std::complex<float>>(size_t(kTempos) * kHarm * kBlock);
        double liking[kTempos];    // most music lies around 100; it only decides between equals such as half and double
        Turns()
        {
            for (int t = 0; t < kTempos; ++t) {
                for (int h = 0; h < kHarm; ++h)
                    for (int i = 0; i < kBlock; ++i) {
                        const double a = -2.0 * kPi * kTimes[h] * beats_per_second(t) * i * kHopSeconds;
                        v[(size_t(t) * kHarm + size_t(h)) * kBlock + size_t(i)] = {float(std::cos(a)), float(std::sin(a))};
                    }
                const double oct = std::log2((kLowest + kStep * t) / 100.0) / 0.7;
                liking[t] = std::exp(-0.5 * oct * oct);
            }
        }
    };
    static const Turns& turns() { static const Turns t; return t; }

    void hop()
    {
        in_hop_ = 0;
        float hit = 0.f;
        static constexpr float w[kBands] = {1.0f, 1.0f, 0.8f, 1.0f, 0.8f, 0.5f};
        const float settle = 0.00124922f;   // over 4 s
        for (int b = 0; b < kBands; ++b) {
            const float l = std::log(sum_[b] / kHop + 1e-6f);
            sum_[b] = 0.f;
            // Against the louder of 10 and 15 ms ago: the wobble inside one bass note is not a hit.
            const float up = std::clamp(l - std::max(before_[b][1], before_[b][2]), 0.f, 3.f);
            before_[b][2] = before_[b][1];
            before_[b][1] = before_[b][0];
            before_[b][0] = l;
            usual_[b] += (up - usual_[b]) * settle;
            hit += w[b] * std::min(up / (usual_[b] + 0.02f), 12.f);
        }
        hits_.push_back(hit);
        if (int(hits_.size()) - done_ >= kBlock + kSide) look();
    }

    void look()
    {
        // This block's hits, against the average of 0.2 s on both sides.
        float x[kBlock];
        double all = 0.0;
        const int n = int(hits_.size());
        double run = 0.0;
        int a = std::max(0, done_ - kSide), b = a;
        for (int i = 0; i < kBlock; ++i) {
            const int from = std::max(0, done_ + i - kSide), to = std::min(n, done_ + i + kSide + 1);
            while (b < to) run += hits_[size_t(b++)];
            while (a < from) run -= hits_[size_t(a++)];
            x[i] = std::max(0.f, hits_[size_t(done_ + i)] - float(run / (2 * kSide + 1)));
            all += x[i];
        }
        const double t0 = double(gone_ + done_) * kHopSeconds;
        done_ += kBlock;
        if (done_ > 4 * kBlock) {   // keep what the next block looks back at
            const int drop = done_ - kSide;
            hits_.erase(hits_.begin(), hits_.begin() + drop);
            done_ -= drop;
            gone_ += drop;
        }
        ++looks_;

        const Turns& T = turns();
        if (at_.empty()) at_.assign(size_t(kTempos) * kHarm, Cx{});
        constexpr double keep = 0.98347145;   // forgets over 30 s
        weight_ = weight_ * keep + all;
        for (int t = 0; t < kTempos; ++t)
            for (int h = 0; h < kHarm; ++h) {
                const std::complex<float>* turn = &T.v[(size_t(t) * kHarm + size_t(h)) * kBlock];
                float re = 0.f, im = 0.f;
                for (int i = 0; i < kBlock; ++i) { re += x[i] * turn[i].real(); im += x[i] * turn[i].imag(); }
                const double ang = -2.0 * kPi * std::fmod(kTimes[h] * beats_per_second(t) * t0, 1.0);
                Cx& s = at_[size_t(t) * kHarm + size_t(h)];
                s = s * keep + Cx(re, im) * Cx(std::cos(ang), std::sin(ang));
            }
        if (all < 5.0 || looks_ < 7 || weight_ <= 0.0) return;   // nothing that hits: the last beat goes on for a while

        const auto score = [&](int t) {
            double s = 0.0;
            for (int h = 0; h < kHarm; ++h) s += kWeight[h] * std::abs(at_[size_t(t) * kHarm + size_t(h)]);
            return s / weight_ * T.liking[t];
        };
        int best = 0;
        double top = -1.0;
        for (int t = 0; t < kTempos; ++t) if (const double s = score(t); s > top) { top = s; best = t; }
        const bool young = looks_ < 20;   // the first 10 s of a song: changes its mind sooner
        const double now = t0 + kBlock * kHopSeconds;
        bool fresh = false;
        const double was_period = cur_ >= 0 ? 1.0 / beats_per_second(cur_) : 0.0;
        if (cur_ < 0) { cur_ = best; fresh = true; }
        else {
            int near_it = cur_;
            for (int t = std::max(0, cur_ - 3); t <= std::min(kTempos - 1, cur_ + 3); ++t) if (score(t) > score(near_it)) near_it = t;
            const bool other = std::abs(best - near_it) > 5 && top > (young ? 1.15 : 1.4) * score(near_it);
            tempo_doubt_ = other ? tempo_doubt_ + 1 : 0;
            if (tempo_doubt_ >= (young ? 2 : 6)) { cur_ = best; fresh = true; }
            else cur_ = near_it;
        }

        // Where the beat lies: how many hits a grid at each of 64 places meets.
        const double bps = beats_per_second(cur_);
        double q[kPhases];
        int place = 0;
        for (int g = 0; g < kPhases; ++g) {
            q[g] = 0.0;
            for (int h = 0; h < kHarm; ++h) {
                const double ang = 2.0 * kPi * double((g * kTimes[h]) % kPhases) / kPhases;
                const Cx s = at_[size_t(cur_) * kHarm + size_t(h)];
                q[g] += kWeight[h] * (s.real() * std::cos(ang) - s.imag() * std::sin(ang)) / weight_;
            }
            if (q[g] > q[place]) place = g;
        }
        if (fresh) { tempo_doubt_ = place_doubt_ = 0; }
        else {
            const double last = beat_ + std::floor((now - beat_) / was_period) * was_period;   // the last beat, as it was
            const int mid = int(std::lround(last * bps * kPhases));
            const auto wrap = [](int g) { return ((g % kPhases) + kPhases) % kPhases; };
            int here = wrap(mid);
            for (int d = -6; d <= 6; ++d) if (q[wrap(mid + d)] > q[here]) here = wrap(mid + d);
            const int apart = std::abs(wrap(place - here + kPhases / 2) - kPhases / 2);
            const bool other = apart > 6 && q[place] > (young ? 1.1 : 1.25) * std::max(q[here], 1e-6) + 0.005;
            place_doubt_ = other ? place_doubt_ + 1 : 0;
            if (place_doubt_ >= (young ? 2 : 6)) { place_doubt_ = 0; fresh = true; }
            else place = here;
        }
        // Between the 64 places, from the neighbours.
        const double l = q[(place + kPhases - 1) % kPhases], c = q[place], r = q[(place + 1) % kPhases];
        const double bend = l - 2.0 * c + r;
        const double fine = bend < -1e-12 ? std::clamp(0.5 * (l - r) / bend, -0.5, 0.5) : 0.0;
        const double period = 1.0 / bps;
        double beat = (place + fine) / kPhases * period;
        beat += std::floor((now - beat) / period) * period;
        if (fresh) { beat_ = beat; count_ = 0; for (double& v : bar_) v = 0.0; }
        else {
            // The same beat: move part of the way, so the lights don't jump.
            const double steps = std::round((beat - beat_) / period);
            const double off = beat - beat_ - steps * period;
            beat_ = beat - 0.6 * off;
            count_ += (long long)steps;
        }

        // The first beat of a bar: the one of every four that is hit hardest. Kept unless another is clearly stronger.
        for (double& v : bar_) v *= 0.98;
        int k = 0;
        for (double p = beat_; p >= t0; p -= period, ++k) {
            const int i = int((p - t0) / kHopSeconds);
            float hard = 0.f;
            for (int j = std::max(0, i - 3); j <= std::min(kBlock - 1, i + 3); ++j) hard = std::max(hard, x[j]);
            bar_[((count_ - k) % 4 + 4) % 4] += hard;
        }
        int first = 0;
        for (int i = 1; i < 4; ++i) if (bar_[i] > bar_[first]) first = i;
        if (bar_[first] > 1.25 * bar_[first_]) first_ = first;

        std::lock_guard<std::mutex> lk(mu_);
        out_.ok = true;
        out_.anchor = start_ + (beat_ / kHopSeconds + 0.5) * kHop;
        out_.period = period * kRate;
        out_.good_until = double(frame_) + 15.0 * kRate;
        out_.bar = int(((count_ - first_) % 4 + 4) % 4);
    }

    // The writer's side.
    float lp1_[kBands - 1] = {}, lp2_[kBands - 1] = {}, sum_[kBands] = {};
    float before_[kBands][3] = {}, usual_[kBands] = {0.05f, 0.05f, 0.05f, 0.05f, 0.05f, 0.05f};
    uint64_t frame_ = 0;
    int in_hop_ = 0;
    double start_ = 0.0;             // the frame the counting of hops began
    std::vector<float> hits_;        // from hop gone_ on
    long long gone_ = 0;
    int done_ = 0, looks_ = 0;
    double weight_ = 0.0;
    std::vector<Cx> at_;             // per tempo: the running sums
    int cur_ = -1, tempo_doubt_ = 0, place_doubt_ = 0;
    double beat_ = 0.0;              // the newest beat, in seconds since start_
    long long count_ = 0;            // its number
    double bar_[4] = {};
    int first_ = 0;

    mutable std::mutex mu_;          // out_: read by the game's threads
    Out out_;
};

} // namespace fm
