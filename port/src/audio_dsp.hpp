// SPDX-License-Identifier: GPL-3.0-or-later
// Real-time stereo 3-band biquad equalizer and equal-power crossfade mixer.
// Operates in-place on interleaved stereo int16 PCM; zero heap allocation on the
// hot path and exact bypass when disabled.
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fm {

enum class EqPreset : int {
    flat = 0,
    bass = 1,
    vocal = 2,
    warm = 3,
    treble = 4,
};

inline int parse_eq_preset(const std::string& raw)
{
    std::string s;
    s.reserve(raw.size());
    for (unsigned char c : raw) s.push_back(static_cast<char>(std::tolower(c)));
    if (s == "bass" || s == "bass_boost" || s == "1") return static_cast<int>(EqPreset::bass);
    if (s == "vocal" || s == "2") return static_cast<int>(EqPreset::vocal);
    if (s == "warm" || s == "3") return static_cast<int>(EqPreset::warm);
    if (s == "treble" || s == "4") return static_cast<int>(EqPreset::treble);
    return static_cast<int>(EqPreset::flat);
}

// RBJ Audio EQ Cookbook stereo biquad (Direct Form II Transposed).
struct StereoBiquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1[2]{0.0, 0.0};
    double z2[2]{0.0, 0.0};

    void reset_state()
    {
        z1[0] = z1[1] = 0.0;
        z2[0] = z2[1] = 0.0;
    }

    void set_identity()
    {
        b0 = 1.0;
        b1 = b2 = a1 = a2 = 0.0;
    }

    void set_low_shelf(double rate, double freq_hz, double gain_db, double q = 0.70710678)
    {
        if (rate <= 0.0 || freq_hz <= 0.0 || freq_hz >= rate * 0.45 || std::fabs(gain_db) < 0.05) {
            set_identity();
            return;
        }
        constexpr double kPi = 3.14159265358979323846;
        const double A = std::pow(10.0, gain_db / 40.0);
        const double w0 = 2.0 * kPi * freq_hz / rate;
        const double cos_w0 = std::cos(w0);
        const double sin_w0 = std::sin(w0);
        const double alpha = sin_w0 / (2.0 * q);
        const double two_sqrt_a_alpha = 2.0 * std::sqrt(A) * alpha;

        const double a0 = (A + 1.0) + (A - 1.0) * cos_w0 + two_sqrt_a_alpha;
        b0 = (A * ((A + 1.0) - (A - 1.0) * cos_w0 + two_sqrt_a_alpha)) / a0;
        b1 = (2.0 * A * ((A - 1.0) - (A + 1.0) * cos_w0)) / a0;
        b2 = (A * ((A + 1.0) - (A - 1.0) * cos_w0 - two_sqrt_a_alpha)) / a0;
        a1 = (-2.0 * ((A - 1.0) + (A + 1.0) * cos_w0)) / a0;
        a2 = ((A + 1.0) + (A - 1.0) * cos_w0 - two_sqrt_a_alpha) / a0;
    }

    void set_peaking(double rate, double freq_hz, double gain_db, double q = 1.0)
    {
        if (rate <= 0.0 || freq_hz <= 0.0 || freq_hz >= rate * 0.45 || std::fabs(gain_db) < 0.05) {
            set_identity();
            return;
        }
        constexpr double kPi = 3.14159265358979323846;
        const double A = std::pow(10.0, gain_db / 40.0);
        const double w0 = 2.0 * kPi * freq_hz / rate;
        const double cos_w0 = std::cos(w0);
        const double sin_w0 = std::sin(w0);
        const double alpha = sin_w0 / (2.0 * q);

        const double a0 = 1.0 + alpha / A;
        b0 = (1.0 + alpha * A) / a0;
        b1 = (-2.0 * cos_w0) / a0;
        b2 = (1.0 - alpha * A) / a0;
        a1 = (-2.0 * cos_w0) / a0;
        a2 = (1.0 - alpha / A) / a0;
    }

    void set_high_shelf(double rate, double freq_hz, double gain_db, double q = 0.70710678)
    {
        if (rate <= 0.0 || freq_hz <= 0.0 || freq_hz >= rate * 0.45 || std::fabs(gain_db) < 0.05) {
            set_identity();
            return;
        }
        constexpr double kPi = 3.14159265358979323846;
        const double A = std::pow(10.0, gain_db / 40.0);
        const double w0 = 2.0 * kPi * freq_hz / rate;
        const double cos_w0 = std::cos(w0);
        const double sin_w0 = std::sin(w0);
        const double alpha = sin_w0 / (2.0 * q);
        const double two_sqrt_a_alpha = 2.0 * std::sqrt(A) * alpha;

        const double a0 = (A + 1.0) - (A - 1.0) * cos_w0 + two_sqrt_a_alpha;
        b0 = (A * ((A + 1.0) + (A - 1.0) * cos_w0 + two_sqrt_a_alpha)) / a0;
        b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cos_w0)) / a0;
        b2 = (A * ((A + 1.0) + (A - 1.0) * cos_w0 - two_sqrt_a_alpha)) / a0;
        a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cos_w0)) / a0;
        a2 = ((A + 1.0) - (A - 1.0) * cos_w0 - two_sqrt_a_alpha) / a0;
    }

    inline double step(double x, int ch)
    {
        const double y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return y;
    }
};

class EqProcessor {
public:
    void configure(int preset, unsigned rate)
    {
        preset = std::clamp(preset, 0, 4);
        if (rate == 0) rate = 48000;
        if (preset == preset_ && rate == rate_) return;
        const bool rate_changed = rate != rate_;
        preset_ = preset;
        rate_ = rate;

        double low = 0.0, mid = 0.0, high = 0.0;
        double trim_db = 0.0;
        switch (static_cast<EqPreset>(preset_)) {
            case EqPreset::flat:
                break;
            case EqPreset::bass:
                low = 5.0; mid = -0.5; high = 1.0; trim_db = -2.0;
                break;
            case EqPreset::vocal:
                low = -1.5; mid = 4.0; high = 1.5; trim_db = -1.5;
                break;
            case EqPreset::warm:
                low = 3.0; mid = 1.0; high = -2.5; trim_db = -1.2;
                break;
            case EqPreset::treble:
                low = -1.0; mid = 1.0; high = 4.5; trim_db = -1.5;
                break;
        }
        trim_ = std::pow(10.0, trim_db / 20.0);
        bands_[0].set_low_shelf(static_cast<double>(rate_), 110.0, low);
        bands_[1].set_peaking(static_cast<double>(rate_), 2200.0, mid, 1.0);
        bands_[2].set_high_shelf(static_cast<double>(rate_), 8500.0, high);
        if (rate_changed) reset();
    }

    void reset()
    {
        for (auto& band : bands_) band.reset_state();
    }

    int preset() const { return preset_; }

    void process(int16_t* stereo, size_t frames)
    {
        if (preset_ == 0 || !stereo || frames == 0) return;
        for (size_t f = 0; f < frames; ++f) {
            for (int ch = 0; ch < 2; ++ch) {
                double s = static_cast<double>(stereo[f * 2 + ch]) * (1.0 / 32768.0);
                s = bands_[0].step(s, ch);
                s = bands_[1].step(s, ch);
                s = bands_[2].step(s, ch);
                s *= trim_;
                // Soft-knee saturation above 0.92 prevents harsh digital clipping on heavy bass boosts.
                if (s > 0.92) s = 0.92 + 0.08 * std::tanh((s - 0.92) / 0.08);
                else if (s < -0.92) s = -0.92 + 0.08 * std::tanh((s + 0.92) / 0.08);
                stereo[f * 2 + ch] = static_cast<int16_t>(std::clamp(s * 32767.0, -32768.0, 32767.0));
            }
        }
    }

private:
    int preset_ = 0;
    unsigned rate_ = 0;
    double trim_ = 1.0;
    std::array<StereoBiquad, 3> bands_{};
};

// Equal-power stereo crossfade mixer that blends a pre-captured outgoing tail
// into the start of an incoming track, linearly resampling if rates differ.
class CrossfadeMixer {
public:
    static constexpr size_t kMaxTailFrames = 48000u * 8u;

    void begin(std::vector<int16_t> tail_stereo, unsigned tail_rate)
    {
        clear();
        const size_t frames = tail_stereo.size() / 2;
        if (frames < 64 || tail_rate == 0) return;
        const size_t capped = std::min(frames, kMaxTailFrames);
        tail_stereo.resize(capped * 2);
        tail_ = std::move(tail_stereo);
        tail_rate_ = tail_rate;
        tail_frames_ = capped;
        in_pos_ = 0;
        in_total_ = 0;
        in_rate_ = 0;
    }

    void clear()
    {
        tail_.clear();
        tail_rate_ = 0;
        tail_frames_ = 0;
        in_pos_ = 0;
        in_total_ = 0;
        in_rate_ = 0;
    }

    bool active() const { return !tail_.empty() && tail_frames_ > 0; }

    void mix(int16_t* incoming, size_t frames, unsigned in_rate)
    {
        if (!active() || !incoming || frames == 0 || in_rate == 0) return;
        if (in_rate_ == 0) {
            in_rate_ = in_rate;
            in_total_ = std::max<size_t>(
                1, static_cast<size_t>(static_cast<double>(tail_frames_) * in_rate_ / tail_rate_));
        }
        constexpr double kHalfPi = 1.57079632679489661923;
        const double step = static_cast<double>(tail_rate_) / static_cast<double>(in_rate_);
        const size_t todo = std::min(frames, in_total_ > in_pos_ ? in_total_ - in_pos_ : 0);
        for (size_t i = 0; i < todo; ++i) {
            const size_t idx = in_pos_ + i;
            const double t = (static_cast<double>(idx) + 0.5) / static_cast<double>(in_total_);
            const double out_g = std::cos(t * kHalfPi);
            const double in_g = std::sin(t * kHalfPi);

            const double src_f = static_cast<double>(idx) * step;
            const size_t i0 = std::min(static_cast<size_t>(src_f), tail_frames_ - 1);
            const size_t i1 = std::min(i0 + 1, tail_frames_ - 1);
            const double frac = src_f - static_cast<double>(i0);

            for (int ch = 0; ch < 2; ++ch) {
                const double s0 = static_cast<double>(tail_[i0 * 2 + ch]);
                const double s1 = static_cast<double>(tail_[i1 * 2 + ch]);
                const double out_s = s0 + (s1 - s0) * frac;
                const double in_s = static_cast<double>(incoming[i * 2 + ch]);
                const double blended = out_s * out_g + in_s * in_g;
                incoming[i * 2 + ch] = static_cast<int16_t>(std::clamp(blended, -32768.0, 32767.0));
            }
        }
        in_pos_ += todo;
        if (in_pos_ >= in_total_) clear();
    }

private:
    std::vector<int16_t> tail_;
    unsigned tail_rate_ = 0;
    size_t tail_frames_ = 0;
    unsigned in_rate_ = 0;
    size_t in_total_ = 0;
    size_t in_pos_ = 0;
};

} // namespace fm
