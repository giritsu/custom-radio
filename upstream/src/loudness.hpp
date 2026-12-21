// loudness.hpp  --  how loud a song is, the way ReplayGain 2.0 measures it (no game code, no Windows code).
//
// EBU R128 / ITU-R BS.1770-4 integrated loudness: K-weighting, 400 ms blocks every 100 ms, an absolute
// gate at -70 LUFS and a relative gate 10 LU below the ungated level. Also keeps the sample peak.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace fm {

class LoudnessMeter {
public:
    void reset(unsigned rate, unsigned channels);
    // Interleaved 16-bit samples, any number of frames per call.
    void add(const int16_t* samples, size_t frames);
    // Integrated loudness in LUFS; a very low value (-200) when the song is silent.
    double integrated() const;
    double peak() const { return peak_; }   // 0..1
    double seconds() const { return rate_ ? (double)frames_ / rate_ : 0.0; }

private:
    struct Biquad {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        double z1[2] = {}, z2[2] = {};
        double run(double x, unsigned c)
        {
            const double y = b0 * x + z1[c];
            z1[c] = b1 * x - a1 * y + z2[c];
            z2[c] = b2 * x - a2 * y;
            return y;
        }
    };
    Biquad shelf_, highpass_;
    unsigned rate_ = 0, ch_ = 0;
    size_t sub_len_ = 0, sub_fill_ = 0;   // 100 ms sub-blocks
    double sub_sum_ = 0;
    double last_subs_[4] = {};
    int subs_seen_ = 0;
    std::vector<double> blocks_;          // mean square of each 400 ms block
    double peak_ = 0;
    uint64_t frames_ = 0;
};

// ReplayGain 2.0 reference level: a song at -18 LUFS gets 0 dB.
constexpr double kReplayGainRef = -18.0;

} // namespace fm
