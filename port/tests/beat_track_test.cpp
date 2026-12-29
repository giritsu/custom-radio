// Plays made-up music through the beat finder (src/beat_track.hpp) and checks the beat against the known one: dance
// music at many tempos, swing, a quiet part, a volume change, a new song, and music with no beat at all.
// Usage: gta6cr_beat_track [16-bit stereo 48 kHz raw file: prints what it finds]
#include "../src/platform/beat_track.hpp"
#include "../src/platform/beat_gate.hpp"
#include "../src/platform/song_part.hpp"
#include <chrono>
#include <cstdio>
#include <memory>
#include <random>
#include <cmath>
#include <cstring>
#include <limits>

namespace {
constexpr double kPi = 3.14159265358979;
constexpr double kRate = 48000.0;
int g_failed = 0;

void check(bool ok, const char* what, double got = 0.0, double want = 0.0)
{
    if (!ok) { ++g_failed; printf("FAIL  %s (got %.3f, want %.3f)\n", what, got, want); }
}

// A drum machine: bass drum, clap, hi-hats, a bass line and noise.
struct Song {
    double bpm = 124, start = 0.0, swing = 0.0, level = 0.5;
    bool kick = true, clap = true, hats = true, bass = true, four = true;
    std::mt19937 rng{7};
    double noise() { return double(rng() % 20001) / 10000.0 - 1.0; }
    float at(double t)
    {
        const double beat = 60.0 / bpm;
        const double p = (t - start) / beat;
        if (p < 0) return 0.f;
        const long long n = (long long)std::floor(p);
        const double in = (p - double(n)) * beat;
        double v = 0.0;
        if (kick && (four || n % 4 == 0 || n % 4 == 2)) v += std::exp(-in * 18.0) * std::sin(2 * kPi * (50 * in + 3.5 * (1 - std::exp(-in * 40))));
        if (clap && n % 2 == 1) v += 0.5 * std::exp(-in * 25.0) * noise();
        if (hats) {
            const double half = beat * (0.5 + swing);
            const double h = in < half ? in : in - half;
            v += 0.18 * std::exp(-h * 60.0) * noise();
        }
        if (bass) v += 0.25 * std::sin(2 * kPi * (n % 8 < 4 ? 55.0 : 65.4) * t) * (0.4 + 0.6 * std::min(1.0, in / beat));
        v += 0.01 * noise();
        return float(v * level);
    }
};

// Seconds the found beat is off from the true one, over 4 s from now on; bpm_out: the tempo.
struct Error { bool ok; double worst; double bpm; };
Error measure(const fm::BeatTracker& t, const Song& s, double now)
{
    Error e{true, 0.0, 0.0};
    const double beat = 60.0 / s.bpm;
    for (double x = now - 1.0; x < now; x += 0.05) {   // you hear a moment before what was written last
        const fm::Beat b = t.at(x * kRate);
        if (!b.ok) { e.ok = false; return e; }
        const double off = std::fabs(std::remainder(x + b.next - s.start, beat));
        e.worst = std::max(e.worst, off);
        e.bpm = b.bpm;
        if (b.next < 0 || b.next > 60.0 / b.bpm + 1e-3 || b.bar < 1 || b.bar > 4) e.ok = false;
    }
    return e;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc > 1) {   // a real recording
        FILE* f = nullptr;
        if (!(f = fopen(argv[1], "rb"))) { puts("cannot open the file"); return 2; }
        auto t = std::make_unique<fm::BeatTracker>();
        short lr[2];
        for (uint64_t i = 1; fread(lr, 4, 1, f) == 1; ++i) {
            t->sample(lr[0] / 32768.f, lr[1] / 32768.f);
            if (i % (48000 * 5) == 0) {
                const fm::Beat b = t->at(double(i) - 24000);
                printf("%4.0f s  %s  %.2f bpm  next %.3f s  beat %d\n", i / kRate, b.ok ? "beat" : "none", b.bpm, b.next, b.bar);
            }
        }
        fclose(f);
        return 0;
    }

    // Dance music at many tempos, starting anywhere.
    for (double bpm : {80.0, 90.0, 100.0, 110.0, 118.0, 122.3, 124.0, 126.0, 128.0, 130.0, 138.0, 140.0, 150.0, 160.0, 172.0}) {
        auto t = std::make_unique<fm::BeatTracker>();
        Song s;
        s.bpm = bpm;
        s.start = 0.137;
        double found = -1.0;
        for (int i = 0; i < 48000 * 14; ++i) {
            const float v = s.at(i / kRate);
            t->sample(v, v);
            if (found < 0 && i % 4800 == 0 && t->at(i).ok) found = i / kRate;
        }
        const Error e = measure(*t, s, 14.0);
        char name[80];
        snprintf(name, sizeof name, "%.1f bpm: beat found", bpm);
        check(e.ok, name);
        // (Slow songs may be counted double and fast ones half: the lights then pulse twice as often or half as often.)
        const double octave = std::round(std::log2(e.bpm / bpm));
        const double plain = e.bpm / std::pow(2.0, octave);
        snprintf(name, sizeof name, "%.1f bpm: tempo", bpm);
        check(std::fabs(plain - bpm) < 0.6 && std::fabs(octave) <= 1, name, e.bpm, bpm);
        if (octave == 0) {
            snprintf(name, sizeof name, "%.1f bpm: on the beat within 25 ms", bpm);
            check(e.worst < 0.025, name, e.worst, 0.0);
        }
        snprintf(name, sizeof name, "%.1f bpm: found within 5 s", bpm);
        check(found > 0 && found <= 5.0, name, found, 5.0);
        if (bpm >= 100 && bpm <= 140) { snprintf(name, sizeof name, "%.1f bpm: not half or double", bpm); check(octave == 0, name, e.bpm, bpm); }
        printf("      %.1f bpm: found %.2f after %.1f s, at most %.0f ms off\n", bpm, e.bpm, found, e.worst * 1000);
    }

    // Swing, and a drum on two of four beats only.
    for (int kind = 0; kind < 2; ++kind) {
        auto t = std::make_unique<fm::BeatTracker>();
        Song s;
        s.bpm = kind ? 96.0 : 120.0;
        s.swing = kind ? 0.0 : 0.12;
        s.four = kind == 0;
        for (int i = 0; i < 48000 * 14; ++i) { const float v = s.at(i / kRate); t->sample(v, v); }
        const Error e = measure(*t, s, 14.0);
        const double octave = std::round(std::log2(std::max(1e-3, e.bpm / s.bpm)));
        check(e.ok && std::fabs(e.bpm / std::pow(2.0, octave) - s.bpm) < 0.8, kind ? "half-time drums: tempo" : "swing: tempo", e.bpm, s.bpm);
    }

    // A long song stays on the beat through a quiet part and a big volume change; then a new song at another tempo.
    {
        auto t = std::make_unique<fm::BeatTracker>();
        Song s;
        s.bpm = 125.0;
        int lost = 0, jumps = 0;
        double at = -1.0;
        for (int i = 0; i < 48000 * 60; ++i) {
            const double sec = i / kRate;
            s.kick = !(sec > 25 && sec < 33);           // the drums drop out for 8 s
            s.clap = s.hats = s.kick;
            s.level = sec > 45 ? 0.08 : 0.5;
            const float v = s.at(sec);
            t->sample(v, v);
            if (sec > 6 && i % 480 == 0) {
                const fm::Beat b = t->at(i - 14400.0);
                if (!b.ok) { ++lost; continue; }
                const double beat = i - 14400.0 + b.next * kRate;
                if (at > 0) {
                    const double step = std::remainder(beat - at, 48000.0 * 60 / b.bpm);
                    if (std::fabs(step) > 48000 * 0.03) ++jumps;
                }
                at = beat;
            }
        }
        check(lost == 0, "a quiet part does not lose the beat", lost);
        check(jumps == 0, "the beat never jumps within a song", jumps);
        const Error e = measure(*t, s, 60.0);
        check(e.ok && std::fabs(e.bpm - 125.0) < 0.5 && e.worst < 0.025, "still on the beat after a minute", e.worst);
        t->restart();
        check(t->at(double(t->frame())).ok, "a new song: the last beat goes on until the new one is found");
        Song b;
        b.bpm = 140.0;
        b.start = 60.05;
        for (int i = 48000 * 60; i < 48000 * 70; ++i) { const float v = b.at(i / kRate); t->sample(v, v); }
        const Error n = measure(*t, b, 70.0);
        check(n.ok && std::fabs(n.bpm - 140.0) < 0.6 && n.worst < 0.03, "the new song's beat within 10 s", n.bpm, 140.0);
    }

    // The bar: beats count 1 2 3 4 1 2 3 4.
    {
        auto t = std::make_unique<fm::BeatTracker>();
        Song s;
        s.bpm = 120.0;
        for (int i = 0; i < 48000 * 10; ++i) { const float v = s.at(i / kRate); t->sample(v, v); }
        int before = 0, wrong = 0;
        for (double x = 9.0 * kRate; x < 13.0 * kRate; x += 4800) {
            const int bar = t->at(x).bar;
            if (before && bar != before && bar != before % 4 + 1) ++wrong;
            before = bar;
        }
        check(wrong == 0, "the beats of a bar count up in order", wrong);
    }

    // No beat: silence and steady noise. And the last beat runs out when the music stays quiet.
    {
        auto t = std::make_unique<fm::BeatTracker>();
        for (int i = 0; i < 48000 * 12; ++i) t->sample(0.f, 0.f);
        check(!t->at(48000.0 * 11.5).ok, "silence has no beat");
        Song s;
        for (int i = 48000 * 12; i < 48000 * 24; ++i) { const float v = s.at(i / kRate); t->sample(v, v); }
        check(t->at(48000.0 * 23.5).ok, "a beat after silence");
        for (int i = 48000 * 24; i < 48000 * 50; ++i) t->sample(0.f, 0.f);
        check(!t->at(48000.0 * 49.5).ok, "the beat ends when the music does");
    }

    // The dance check signature this title build uses (the Win64 leaf itself can't be called
    // through a SysV C function pointer; beat_lights.rs tests the replacement decision).
    {
        uint8_t game[40]{};
        std::memcpy(game, fm::kBeatGateGame, sizeof fm::kBeatGateGame);
        const int32_t to = 32 - 8;
        const float most = 220.f;
        std::memcpy(game + 4, &to, 4);
        std::memcpy(game + 32, &most, 4);
        check(fm::beat_gate_matches(game), "the game's check is recognised");
        check(!fm::beat_gate_matches(fm::kBeatGateCode), "other code is not");
    }

    // Calm, normal and wild parts: a loud part, a break without bass, a quiet part, loud again; and at half the volume.
    for (float volume : {1.f, 0.1f}) {
        auto p = std::make_unique<fm::PartFinder>();
        double phase = 0.0, high = 0.0;
        const auto play = [&](double secs, float bass, float rest) {
            int changes = 0, was = p->part();
            for (int i = 0; i < int(secs * kRate); ++i) {
                phase += 6.283185307 * 60.0 / kRate;
                high += 6.283185307 * 900.0 / kRate;
                const float x = volume * (bass * float(std::sin(phase)) + rest * float(std::sin(high)));
                p->sample(x, x);
                if (p->part() != was) { was = p->part(); ++changes; }
            }
            return changes;
        };
        play(20, 0.5f, 0.3f);
        check(p->part() == fm::PartFinder::kWild, "loud with bass: wild", p->part(), 3);
        play(15, 0.15f, 0.15f);
        check(p->part() == fm::PartFinder::kNormal, "quieter: normal", p->part(), 2);
        play(15, 0.01f, 0.05f);
        check(p->part() == fm::PartFinder::kCalm, "a break: calm", p->part(), 1);
        check(play(12, 0.5f, 0.3f) <= 2, "no flicker on the way back");
        check(p->part() == fm::PartFinder::kWild, "the drop: wild again", p->part(), 3);
        check(play(20, 0.f, 0.f) == 0, "silence changes nothing");
    }

    // Cheap enough for the thread that writes the music.
    {
        auto t = std::make_unique<fm::BeatTracker>();
        std::vector<float> v(48000 * 20);
        Song s;
        for (size_t i = 0; i < v.size(); ++i) v[i] = s.at(double(i) / kRate);
        const auto a = std::chrono::steady_clock::now();
        for (float x : v) t->sample(x, x);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
        printf("      20 s of music took %.0f ms (%.2f%% of one core)\n", ms, ms / 200.0);
        check(ms < 600, "costs under 3% of one core", ms, 600);
    }
    puts(g_failed ? "FAILED" : "PASS  beat finder");
    return g_failed ? 1 : 0;
}
