// MPC Simple - DSP building blocks shared by our effects (our own code;
// textbook DSP).
#pragma once
#include "mpcs_effect.h"
#include <algorithm>
#include <complex>
#include <cstring>
#include <cstdint>
#include <vector>

namespace mpcs::fx {

// RBJ cookbook biquad, transposed direct form II, 2 channels.
struct Biquad {
    enum Kind { LP, HP, BP, Peak, LowShelf, HighShelf };
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1[2]{}, z2[2]{};
    void set(Kind k, float f, float q, float gainDb, float sr) {
        f = std::clamp(f, 10.0f, sr * 0.49f);
        q = std::max(q, 0.05f);
        const float A = std::pow(10.0f, gainDb / 40.0f);
        const float w = 2 * kPi * f / sr, cw = std::cos(w), sw = std::sin(w), al = sw / (2 * q);
        float B0, B1, B2, A0, A1, A2;
        switch (k) {
            case LP: B0 = (1 - cw) / 2; B1 = 1 - cw; B2 = B0; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break;
            case HP: B0 = (1 + cw) / 2; B1 = -(1 + cw); B2 = B0; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break;
            case BP: B0 = al; B1 = 0; B2 = -al; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break;
            case Peak: B0 = 1 + al * A; B1 = -2 * cw; B2 = 1 - al * A; A0 = 1 + al / A; A1 = -2 * cw; A2 = 1 - al / A; break;
            case LowShelf: {
                const float s = 2 * std::sqrt(A) * al;
                B0 = A * ((A + 1) - (A - 1) * cw + s); B1 = 2 * A * ((A - 1) - (A + 1) * cw); B2 = A * ((A + 1) - (A - 1) * cw - s);
                A0 = (A + 1) + (A - 1) * cw + s; A1 = -2 * ((A - 1) + (A + 1) * cw); A2 = (A + 1) + (A - 1) * cw - s;
                break;
            }
            default: {   // HighShelf
                const float s = 2 * std::sqrt(A) * al;
                B0 = A * ((A + 1) + (A - 1) * cw + s); B1 = -2 * A * ((A - 1) + (A + 1) * cw); B2 = A * ((A + 1) + (A - 1) * cw - s);
                A0 = (A + 1) - (A - 1) * cw + s; A1 = 2 * ((A - 1) - (A + 1) * cw); A2 = (A + 1) - (A - 1) * cw - s;
                break;
            }
        }
        b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
    }
    // The response at f Hz (for a page's curve), in dB.
    float magDb(float f, float sr) const {
        const std::complex<float> e1 = std::polar(1.0f, -2 * kPi * f / sr), e2 = e1 * e1;
        const float m = std::abs((b0 + b1 * e1 + b2 * e2) / (1.0f + a1 * e1 + a2 * e2));
        return 20.0f * std::log10(std::fmax(m, 1e-6f));
    }
    float run(int ch, float x) {
        const float y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return y;
    }
    void reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0; }
};

// PolyBLEP residual: subtract from a naive saw / square at each wrap (t =
// phase 0..1, dt = phase increment) to remove most of the aliasing.
inline float polyBlep(float t, float dt) {
    if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
    if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
    return 0.0f;
}
// MIDI note -> Hz (A4 = 69 = 440 Hz).
inline float noteHz(float note) { return 440.0f * std::pow(2.0f, (note - 69.0f) / 12.0f); }

// Resonance 0..100 % -> Q 0.707..12 (no bump at 0).
inline float resoQ(float pct) { return 0.7071f * std::pow(17.0f, std::clamp(pct, 0.0f, 100.0f) / 100.0f); }

// A delay line with fractional (linear) reads.
struct DelayLine {
    std::vector<float> buf; size_t w = 0;
    void init(size_t n) { buf.assign(std::max<size_t>(n, 4), 0.0f); w = 0; }
    void push(float x) { buf[w] = x; if (++w == buf.size()) w = 0; }
    // The sample pushed d pushes ago (1 = the newest), interpolated.
    // (QA 2026-11-13: the position in whole samples + a fraction; a float
    // position on a long buffer had 1/16-sample steps.)
    float read(float d) const {
        const size_t n = buf.size();
        d = std::clamp(d, 1.0f, (float)n - 2);
        const size_t di = (size_t)d;
        const float fr = d - (float)di;
        const size_t a = w >= di ? w - di : w + n - di;      // di pushes ago
        const size_t b = a == 0 ? n - 1 : a - 1;             // di + 1 pushes ago
        return buf[a] + (buf[b] - buf[a]) * fr;
    }
    void clear() { std::fill(buf.begin(), buf.end(), 0.0f); }
};

// A one-pole smoother for a gain (no zipper; QA 2026-11-13). The first value
// after prepare() is taken as it is.
struct Smoother {
    float y = 0, k = 1; bool fresh = true;
    void prepare(float sr, float sec = 0.015f) { k = 1.0f - std::exp(-1.0f / (std::max(sec, 1e-4f) * std::max(sr, 1.0f))); fresh = true; }
    float next(float target) {
        if (fresh) { y = target; fresh = false; return y; }
        y += k * (target - y);
        if (std::fabs(target - y) < 1e-7f) y = target;
        return y;
    }
    // Where it is n frames on (for a ramp across a block).
    float block(float target, int n) {
        if (fresh) { y = target; fresh = false; return y; }
        y = target + (y - target) * std::pow(1.0f - k, (float)std::max(0, n));
        if (std::fabs(target - y) < 1e-7f) y = target;
        return y;
    }
};

// Cheap log2 / exp2 (polynomial fits, ~0.001 dB as dB) for per-sample
// level detectors (QA 2026-11-13: log10 / pow each sample).
inline float approxLog2(float x) {
    x = std::fmax(x, 1e-30f);
    uint32_t i; std::memcpy(&i, &x, 4);
    const float e = (float)((int)((i >> 23) & 255) - 127);
    i = (i & 0x007FFFFFu) | 0x3F800000u;
    float m; std::memcpy(&m, &i, 4);                  // 1..2
    return e + (((-0.0791538344f * m + 0.628841485f) * m - 2.0811287f) * m + 4.0284507f) * m - 2.49680593f;
}
inline float approxExp2(float x) {
    x = std::fmin(126.0f, std::fmax(-126.0f, x));
    const float fl = std::floor(x), f = x - fl;
    const float p = ((0.0790201501f * f + 0.224127302f) * f + 0.696837539f) * f + 0.999812182f;
    const uint32_t i = (uint32_t)((int)fl + 127) << 23;
    float s; std::memcpy(&s, &i, 4);
    return p * s;
}
inline float approxLinToDb(float g) { return 6.0205999f * approxLog2(std::fmax(g, 1e-9f)); }
inline float approxDbToLin(float db) { return approxExp2(db * (1.0f / 6.0205999f)); }

// A sine LFO without sin() each sample: a rotating phasor (QA 2026-11-13).
// sin() of the phase, starting at 0; setRate() each block, then next().
struct SineLfo {
    float s = 0, c = 1, rs = 0, rc = 1, w = -1;
    void reset() { s = 0; c = 1; }
    void setRate(float hz, float sr) {
        const float nw = 2 * kPi * hz / sr;
        if (nw != w) { w = nw; rs = std::sin(nw); rc = std::cos(nw); }
        const float k = 1.5f - 0.5f * (s * s + c * c); s *= k; c *= k;   // (kept on the circle)
    }
    float next() { const float y = s; const float s1 = s * rc + c * rs; c = c * rc - s * rs; s = s1; return y; }
};

struct Rng {
    uint32_t s = 0x1234567u;
    float next() { s = s * 1664525u + 1013904223u; return (float)(s >> 8) / 8388608.0f - 1.0f; }   // -1..1
};

// Chorus / flanger: a modulated short delay per side (LFOs 90 degrees apart).
// p = RATE (Hz), DEPTH (%), MIX (%).
struct ModDelay : Dsp {
    bool flanger; DelayLine d[2]; float rate = 1, depth = 0.5f, wet = 0.5f, ph = 0;
    explicit ModDelay(bool fl) : flanger(fl) {}
    void prepare(float sr) override { for (auto& x : d) x.init((size_t)(sr * 0.05f)); }
    void set(const float* p, const Ctx&) override { rate = p[0]; depth = p[1] / 100.0f; wet = p[2] / 100.0f; }
    void process(float* L, float* R, int n, const Ctx& c) override {
        const float inc = 2 * kPi * rate / c.sr;
        const float base = (flanger ? 0.0012f : 0.012f) * c.sr, sweep = (flanger ? 0.004f : 0.006f) * c.sr * depth;
        float* io[2] = { L, R };
        for (int i = 0; i < n; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                const float lfo = 0.5f + 0.5f * std::sin(ph + ch * kPi * 0.5f);
                const float y = d[ch].read(base + sweep * lfo);
                d[ch].push(io[ch][i] + (flanger ? y * 0.6f : 0.0f));
                io[ch][i] = mix(io[ch][i], y, wet);
            }
            ph += inc; if (ph > 2 * kPi) ph -= 2 * kPi;
        }
    }
};

// Low / high / band pass. p = CUTOFF (Hz), RESONANCE (%).
struct FilterDsp : Dsp {
    Biquad::Kind kind; Biquad bq; float kf = -1, kq = -1;
    explicit FilterDsp(Biquad::Kind k) : kind(k) {}
    void prepare(float) override { kf = kq = -1; bq.reset(); }
    void set(const float* p, const Ctx& c) override {
        const float q = kind == Biquad::BP ? 0.5f + resoQ(p[1]) : resoQ(p[1]);
        if (kf != p[0] || kq != q) { bq.set(kind, p[0], q, 0, c.sr); kf = p[0]; kq = q; }
    }
    void process(float* L, float* R, int n, const Ctx&) override {
        for (int i = 0; i < n; ++i) { L[i] = bq.run(0, L[i]); R[i] = bq.run(1, R[i]); }
    }
};

} // namespace mpcs::fx
