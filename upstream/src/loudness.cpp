// loudness.cpp  --  see loudness.hpp.
#include "loudness.hpp"

#include <cmath>

namespace fm {

void LoudnessMeter::reset(unsigned rate, unsigned channels)
{
    *this = LoudnessMeter();
    rate_ = rate;
    ch_ = channels < 1 ? 1 : channels > 2 ? 2 : channels;
    const double pi = 3.14159265358979323846;
    const double fs = rate ? (double)rate : 48000.0;
    // K-weighting stage 1: high shelf (+4 dB above ~1.7 kHz), the same formula libebur128 uses for any rate.
    {
        const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        const double K = std::tan(pi * f0 / fs);
        const double Vh = std::pow(10.0, G / 20.0);
        const double Vb = std::pow(Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;
        shelf_.b0 = (Vh + Vb * K / Q + K * K) / a0;
        shelf_.b1 = 2.0 * (K * K - Vh) / a0;
        shelf_.b2 = (Vh - Vb * K / Q + K * K) / a0;
        shelf_.a1 = 2.0 * (K * K - 1.0) / a0;
        shelf_.a2 = (1.0 - K / Q + K * K) / a0;
    }
    // Stage 2: high pass (~38 Hz).
    {
        const double f0 = 38.13547087602444, Q = 0.5003270373238773;
        const double K = std::tan(pi * f0 / fs);
        const double a0 = 1.0 + K / Q + K * K;
        highpass_.b0 = 1.0;
        highpass_.b1 = -2.0;
        highpass_.b2 = 1.0;
        highpass_.a1 = 2.0 * (K * K - 1.0) / a0;
        highpass_.a2 = (1.0 - K / Q + K * K) / a0;
    }
    sub_len_ = rate ? rate / 10 : 4800;
}

void LoudnessMeter::add(const int16_t* s, size_t frames)
{
    if (!rate_) return;
    for (size_t f = 0; f < frames; ++f) {
        double e = 0;
        for (unsigned c = 0; c < ch_; ++c) {
            const double x = s[f * ch_ + c] / 32768.0;
            const double ax = std::fabs(x);
            if (ax > peak_) peak_ = ax;
            const double y = highpass_.run(shelf_.run(x, c), c);
            e += y * y;   // left and right both weigh 1.0
        }
        sub_sum_ += e;
        if (++sub_fill_ == sub_len_) {
            // A 400 ms block every 100 ms: the mean of the last four 100 ms sub-blocks.
            last_subs_[0] = last_subs_[1];
            last_subs_[1] = last_subs_[2];
            last_subs_[2] = last_subs_[3];
            last_subs_[3] = sub_sum_ / (double)sub_len_;
            if (++subs_seen_ >= 4)
                blocks_.push_back((last_subs_[0] + last_subs_[1] + last_subs_[2] + last_subs_[3]) / 4.0);
            sub_sum_ = 0;
            sub_fill_ = 0;
        }
    }
    frames_ += frames;
}

double LoudnessMeter::integrated() const
{
    auto lufs = [](double ms) { return ms > 0 ? -0.691 + 10.0 * std::log10(ms) : -200.0; };
    const double abs_gate = std::pow(10.0, (-70.0 + 0.691) / 10.0);
    double sum = 0;
    size_t n = 0;
    for (double b : blocks_)
        if (b > abs_gate) { sum += b; ++n; }
    if (!n) return -200.0;
    const double rel_gate = std::pow(10.0, (lufs(sum / n) - 10.0 + 0.691) / 10.0);
    double sum2 = 0;
    size_t n2 = 0;
    for (double b : blocks_)
        if (b > abs_gate && b > rel_gate) { sum2 += b; ++n2; }
    return n2 ? lufs(sum2 / n2) : -200.0;
}

} // namespace fm
