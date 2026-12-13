// Streaming windowed-sinc resampler for any ratio (Kaiser window, 64 taps,
// 512 phases with linear interpolation between them). MPC Simple runs at
// 44.1 kHz and most NAM models are 48 kHz, so the plugin runs
// 44.1 -> 48 -> model -> 48 -> 44.1.
//
// Latency is `kHalf` input samples. process() never allocates after init().
#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace nam {

class Resampler {
public:
    static constexpr int kHalf = 32;        // taps each side of the centre
    static constexpr int kTaps = 2 * kHalf;
    static constexpr int kPhases = 512;

    // maxIn: the most input samples one process() call will be given.
    void init(double inRate, double outRate, int maxIn) {
        step_ = inRate / outRate;
        // Cutoff: just under the lower Nyquist so the transition band fits.
        const double scale = std::min(1.0, outRate / inRate) * 0.94;
        tab_.assign((size_t)(kPhases + 1) * kTaps, 0.0f);
        const double beta = 9.0;
        auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 40; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; };
        const double norm = i0(beta);
        for (int p = 0; p <= kPhases; ++p) {
            const double frac = (double)p / kPhases;
            double sum = 0; double row[kTaps];
            for (int j = 0; j < kTaps; ++j) {
                const double x = (j - kHalf + 1) - frac;               // distance from the output instant
                const double r = x / kHalf;
                double v = 0;
                if (std::fabs(r) < 1.0) {
                    const double a = M_PI * scale * x;
                    const double sinc = std::fabs(a) < 1e-9 ? 1.0 : std::sin(a) / a;
                    v = scale * sinc * i0(beta * std::sqrt(1.0 - r * r)) / norm;
                }
                row[j] = v; sum += v;
            }
            for (int j = 0; j < kTaps; ++j) tab_[(size_t)p * kTaps + j] = (float)(row[j] / sum);   // unity gain at DC
        }
        buf_.assign((size_t)(maxIn + 2 * kTaps + 16), 0.0f);
        reset();
    }
    void reset() {
        std::fill(buf_.begin(), buf_.end(), 0.0f);
        len_ = kHalf; pos_ = kHalf;         // kHalf zeros of history: output starts kHalf samples late
    }
    // Returns the number of samples written to out (<= maxOut).
    int process(const float* in, int n, float* out, int maxOut) {
        if (len_ + n > (int)buf_.size()) n = (int)buf_.size() - len_;      // (cannot happen within maxIn)
        std::memcpy(buf_.data() + len_, in, sizeof(float) * (size_t)n);
        len_ += n;
        int produced = 0;
        while (produced < maxOut) {
            const int c = (int)pos_;
            if (c + kHalf >= len_) break;                                   // needs kHalf samples of look-ahead
            const double frac = pos_ - c;
            const double fp = frac * kPhases;
            const int p = (int)fp; const float f = (float)(fp - p);
            const float* x = buf_.data() + c - kHalf + 1;
            const float* h0 = tab_.data() + (size_t)p * kTaps;
            const float* h1 = h0 + kTaps;
            float a0[4] = {}, a1[4] = {};                                   // four lanes: vectorises without -ffast-math
            for (int j = 0; j < kTaps; j += 4)
                for (int l = 0; l < 4; ++l) { a0[l] += x[j + l] * h0[j + l]; a1[l] += x[j + l] * h1[j + l]; }
            const float y0 = (a0[0] + a0[1]) + (a0[2] + a0[3]), y1 = (a1[0] + a1[1]) + (a1[2] + a1[3]);
            out[produced++] = y0 + (y1 - y0) * f;
            pos_ += step_;
        }
        // drop what can no longer be reached
        const int drop = (int)pos_ - kHalf + 1;
        if (drop > 0) {
            std::memmove(buf_.data(), buf_.data() + drop, sizeof(float) * (size_t)(len_ - drop));
            len_ -= drop; pos_ -= drop;
        }
        return produced;
    }
    // Most output samples process() can make from n input samples.
    int maxOutFor(int n) const { return (int)std::ceil(n / step_) + 2; }

private:
    double step_ = 1, pos_ = 0;
    int len_ = 0;
    std::vector<float> tab_, buf_;
};

} // namespace nam
