// Neural Amp Modeler inference for the MPC Simple plugin: a small, dependency-
// free C++20 reader and runner for .nam files (WaveNet, LSTM, Linear).
//
// This is NOT a copy of NeuralAmpModelerCore. It is written from the .nam
// format as the Python trainer exports it (nam/models/wavenet/_layer_array.py,
// recurrent.py, linear.py), and checked against an independent numpy
// implementation of the same maths (see tests/).
//
// Not supported (loadModel() fails with a message, the plugin then bypasses):
// FiLM, grouped convolutions, condition_dsp, slimmable / packed WaveNets, a
// non-null WaveNet "head" block, head kernel sizes above 1, ConvNet and
// Sequential models.
//
// Real time: process() never allocates or locks. All allocation, parsing and
// prewarming happen in loadModel() (call it on a worker thread).
#pragma once
#include "nam_json.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#if defined(__aarch64__)
#include <cstdint>
#elif defined(__SSE__)
#include <xmmintrin.h>
#endif

namespace nam {

constexpr int kS = 64;      // samples per internal block, and the stride of every scratch row
constexpr int kTile = 16;   // lanes computed together (a block is padded to a multiple)

// ---- denormals: flush them to zero while a model runs -------------------
struct ScopedFlushDenormals {
#if defined(__aarch64__)
    uint64_t saved;
    ScopedFlushDenormals() { asm volatile("mrs %0, fpcr" : "=r"(saved)); const uint64_t n = saved | (1ull << 24); asm volatile("msr fpcr, %0" :: "r"(n)); }
    ~ScopedFlushDenormals() { asm volatile("msr fpcr, %0" :: "r"(saved)); }
#elif defined(__SSE__)
    unsigned saved;
    ScopedFlushDenormals() { saved = _mm_getcsr(); _mm_setcsr(saved | 0x8040u); }
    ~ScopedFlushDenormals() { _mm_setcsr(saved); }
#else
    ScopedFlushDenormals() {}
#endif
};

// ---- activations --------------------------------------------------------
// tanh as a [7/6] Pade approximation on a clamped input: max error ~1e-4 (at the clamp)
// (measured in tests/test_nam.cpp), no libm call, vectorises.
inline float fastTanh(float x) {
    x = x > 4.97f ? 4.97f : (x < -4.97f ? -4.97f : x);
    const float x2 = x * x;
    const float num = x * (135135.0f + x2 * (17325.0f + x2 * (378.0f + x2)));
    const float den = 135135.0f + x2 * (62370.0f + x2 * (3150.0f + x2 * 28.0f));
    const float r = num / den;
    return r > 1.0f ? 1.0f : (r < -1.0f ? -1.0f : r);
}
inline float fastSigmoid(float x) { return 0.5f + 0.5f * fastTanh(0.5f * x); }

enum class Act { Identity, Tanh, ReLU, LeakyReLU, Sigmoid, Hardtanh, Softsign, Softsigmoid, SiLU, LeakyHardtanh };
struct Activation {
    Act t = Act::Tanh;
    float slope = 0.01f;                    // LeakyReLU / PReLU
    float lo = -1, hi = 1, loSlope = 0.01f, hiSlope = 0.01f;   // Hardtanh, LeakyHardtanh
};

inline bool parseActivation(const Json& j, Activation& a, std::string& err) {
    std::string name;
    if (j.isStr()) name = j.s;
    else if (j.isObj()) name = j.has("type") ? j["type"].str() : j["name"].str();
    else { err = "bad activation entry"; return false; }
    const Json* kw = &j;                    // parameters sit beside "type", or under "kwargs"
    if (j.isObj() && j.has("kwargs") && j["kwargs"].isObj()) kw = &j["kwargs"];
    auto num = [&](const char* k, double d) { return kw->isObj() && kw->has(k) ? (*kw)[k].num(d) : d; };
    a = Activation{};
    if (name == "Tanh") a.t = Act::Tanh;
    else if (name == "ReLU") a.t = Act::ReLU;
    else if (name == "LeakyReLU") { a.t = Act::LeakyReLU; a.slope = (float)num("negative_slope", 0.01); }
    else if (name == "PReLU") {
        a.t = Act::LeakyReLU;
        if (kw->isObj() && kw->has("negative_slopes")) { err = "per-channel PReLU is not supported"; return false; }
        a.slope = (float)num("negative_slope", 0.25);
    }
    else if (name == "Sigmoid") a.t = Act::Sigmoid;
    else if (name == "Hardtanh") { a.t = Act::Hardtanh; a.lo = (float)num("min_val", -1); a.hi = (float)num("max_val", 1); }
    else if (name == "LeakyHardtanh") {
        a.t = Act::LeakyHardtanh; a.lo = (float)num("min_val", -1); a.hi = (float)num("max_val", 1);
        a.loSlope = (float)num("min_slope", 0.01); a.hiSlope = (float)num("max_slope", 0.01);
    }
    else if (name == "Softsign") a.t = Act::Softsign;
    else if (name == "Softsigmoid") a.t = Act::Softsigmoid;
    else if (name == "SiLU") a.t = Act::SiLU;
    else if (name == "Identity" || name == "Linear" || name.empty()) a.t = Act::Identity;
    else { err = "unsupported activation '" + name + "'"; return false; }
    return true;
}

inline void applyAct(const Activation& a, float* x, int n) {
    switch (a.t) {
        case Act::Identity: break;
        case Act::Tanh:      for (int i = 0; i < n; ++i) x[i] = fastTanh(x[i]); break;
        case Act::ReLU:      for (int i = 0; i < n; ++i) x[i] = x[i] > 0 ? x[i] : 0; break;
        case Act::LeakyReLU: { const float s = a.slope; for (int i = 0; i < n; ++i) x[i] = x[i] > 0 ? x[i] : s * x[i]; break; }
        case Act::Sigmoid:   for (int i = 0; i < n; ++i) x[i] = fastSigmoid(x[i]); break;
        case Act::Hardtanh:  { const float lo = a.lo, hi = a.hi; for (int i = 0; i < n; ++i) x[i] = x[i] < lo ? lo : (x[i] > hi ? hi : x[i]); break; }
        case Act::Softsign:  for (int i = 0; i < n; ++i) x[i] = x[i] / (1.0f + std::fabs(x[i])); break;
        case Act::Softsigmoid: for (int i = 0; i < n; ++i) x[i] = 0.5f * (1.0f + x[i] / (1.0f + std::fabs(x[i]))); break;
        case Act::SiLU:      for (int i = 0; i < n; ++i) x[i] = x[i] * fastSigmoid(x[i]); break;
        case Act::LeakyHardtanh: {
            const float lo = a.lo, hi = a.hi, ls = a.loSlope, hs = a.hiSlope;
            for (int i = 0; i < n; ++i) { const float v = x[i]; x[i] = v < lo ? (v - lo) * ls + lo : (v > hi ? (v - hi) * hs + hi : v); }
            break;
        }
    }
}

// ---- the compute kernel --------------------------------------------------
// dst[o][t] += sum_k sum_i w[k][o][i] * src_i[t + wpos - (K-1-k)*dil]
// dst rows have stride kS; source row i starts at src + i*srcStride. `np` is a
// multiple of kTile. OB outputs x 16 lanes are kept in registers at a time.
//
// Written with GCC vector types (4 floats: NEON on the unit, SSE elsewhere) so
// the generated code does not depend on what the auto-vectoriser decides at a
// given -O level (measured: GCC 13 -O3 was 2x slower than -O2 on the plain-loop
// version of this kernel).
typedef float v4f __attribute__((vector_size(16), aligned(4)));   // aligned(4): unaligned loads are fine
static_assert(kTile == 16, "convTile is written for 16 lanes");

template <int OB>
__attribute__((always_inline)) inline void convTile(float* dst, const float* w, const float* src, int srcStride, int wpos,
                                                     int K, int dil, int ch, int mid, int o0, int np) {
    for (int t0 = 0; t0 < np; t0 += kTile) {
        v4f acc[OB][4];
#pragma GCC unroll 4
        for (int o = 0; o < OB; ++o) {
            const float* d = dst + (size_t)(o0 + o) * kS + t0;
#pragma GCC unroll 4
            for (int q = 0; q < 4; ++q) acc[o][q] = *reinterpret_cast<const v4f*>(d + 4 * q);
        }
        for (int k = 0; k < K; ++k) {
            const float* base = src + wpos - (K - 1 - k) * dil + t0;
            const float* wk = w + ((size_t)k * mid + o0) * ch;
            for (int i = 0; i < ch; ++i) {
                const float* s = base + (size_t)i * srcStride;
                const v4f s0 = *reinterpret_cast<const v4f*>(s),      s1 = *reinterpret_cast<const v4f*>(s + 4),
                          s2 = *reinterpret_cast<const v4f*>(s + 8),  s3 = *reinterpret_cast<const v4f*>(s + 12);
#pragma GCC unroll 4
                for (int o = 0; o < OB; ++o) {
                    const float wf = wk[(size_t)o * ch + i];
                    const v4f wv = { wf, wf, wf, wf };
                    acc[o][0] += wv * s0; acc[o][1] += wv * s1; acc[o][2] += wv * s2; acc[o][3] += wv * s3;
                }
            }
        }
#pragma GCC unroll 4
        for (int o = 0; o < OB; ++o) {
            float* d = dst + (size_t)(o0 + o) * kS + t0;
#pragma GCC unroll 4
            for (int q = 0; q < 4; ++q) *reinterpret_cast<v4f*>(d + 4 * q) = acc[o][q];
        }
    }
}
inline void convAccum(float* dst, const float* w, const float* src, int srcStride, int wpos,
                      int K, int dil, int ch, int mid, int np) {
    int o = 0;
    for (; o + 4 <= mid; o += 4) convTile<4>(dst, w, src, srcStride, wpos, K, dil, ch, mid, o, np);
    for (; o < mid; ++o) convTile<1>(dst, w, src, srcStride, wpos, K, dil, ch, mid, o, np);
}

// ---- the model interface ------------------------------------------------
struct Net {
    virtual ~Net() = default;
    // Mono in -> mono out at sampleRate. Any n; real-time safe.
    virtual void process(const float* in, float* out, int n) = 0;
    int receptiveField = 1;
    double sampleRate = 48000;
    float loudness = NAN;                   // dB, from the file's metadata (NAN: not there)
    std::string name, architecture;
    // Run silence through so the history holds the model's answer to silence.
    void prewarm() {
        std::vector<float> z(kS, 0.0f), o(kS);
        for (int done = 0; done < receptiveField + 4 * kS; done += kS) process(z.data(), o.data(), kS);
    }
};

// ---- weights reader -----------------------------------------------------
struct Weights {
    const std::vector<float>& w; size_t i = 0; bool bad = false;
    explicit Weights(const std::vector<float>& v) : w(v) {}
    void take(std::vector<float>& dst, size_t n) {
        if (i + n > w.size()) { bad = true; dst.assign(n, 0.0f); return; }
        dst.assign(w.begin() + (long)i, w.begin() + (long)(i + n)); i += n;
    }
};

// ---- WaveNet ------------------------------------------------------------
class WLayer {
public:
    int ch = 0, bott = 0, mid = 0, K = 1, dil = 1, cc = 1, hout = 0;
    enum Gating { None, Gated, Blended } gating = None;
    Activation prim, sec;
    bool has1x1 = true, hasHead1x1 = false;
    std::vector<float> wc, bc, wm, w1, b1, wh, bh;
    int hist = 0, BL = 0, wp = 0;
    std::vector<float> ring;                // [ch][BL]

    void alloc() {
        hist = (K - 1) * dil;
        BL = hist + 2048 + kS;
        ring.assign((size_t)ch * BL, 0.0f);
        wp = hist;
    }
    void rewind() {
        for (int c = 0; c < ch; ++c) {
            float* r = ring.data() + (size_t)c * BL;
            std::memmove(r, r + wp - hist, sizeof(float) * (size_t)hist);
        }
        wp = hist;
    }
    // X: ch rows (stride kS). C: cc rows. Xout: ch rows. H: hout rows, accumulated into.
    void run(const float* X, const float* C, float* Xout, float* H, float* Z, float* G, int n) {
        const int np = (n + kTile - 1) & ~(kTile - 1);
        if (wp + kS > BL) rewind();
        for (int c = 0; c < ch; ++c) std::memcpy(ring.data() + (size_t)c * BL + wp, X + (size_t)c * kS, sizeof(float) * (size_t)n);

        for (int o = 0; o < mid; ++o) {                       // bias + input mixer
            float* z = Z + (size_t)o * kS;
            const float b = bc[(size_t)o];
            for (int t = 0; t < np; ++t) z[t] = b;
            for (int j = 0; j < cc; ++j) {
                const float w = wm[(size_t)o * cc + j]; const float* c = C + (size_t)j * kS;
                for (int t = 0; t < np; ++t) z[t] += w * c[t];
            }
        }
        convAccum(Z, wc.data(), ring.data(), BL, wp, K, dil, ch, mid, np);

        if (gating == None) {
            for (int o = 0; o < bott; ++o) applyAct(prim, Z + (size_t)o * kS, np);
        } else if (gating == Gated) {
            for (int o = 0; o < bott; ++o) {
                float* a = Z + (size_t)o * kS; float* g = Z + (size_t)(bott + o) * kS;
                applyAct(prim, a, np); applyAct(sec, g, np);
                for (int t = 0; t < np; ++t) a[t] *= g[t];
            }
        } else {                                              // Blended: b*prim(x) + (1-b)*x
            float tmp[kS];
            for (int o = 0; o < bott; ++o) {
                float* a = Z + (size_t)o * kS; float* g = Z + (size_t)(bott + o) * kS;
                std::memcpy(tmp, a, sizeof(float) * (size_t)np);
                applyAct(prim, tmp, np); applyAct(sec, g, np);
                for (int t = 0; t < np; ++t) a[t] = g[t] * tmp[t] + (1.0f - g[t]) * a[t];
            }
        }
        // Z rows [0, bott) now hold the layer's activated output.
        if (hasHead1x1) {
            for (int o = 0; o < hout; ++o) { float* g = G + (size_t)o * kS; const float b = bh[(size_t)o]; for (int t = 0; t < np; ++t) g[t] = b; }
            convAccum(G, wh.data(), Z, kS, 0, 1, 0, bott, hout, np);
            for (int o = 0; o < hout; ++o) { float* h = H + (size_t)o * kS; const float* g = G + (size_t)o * kS; for (int t = 0; t < np; ++t) h[t] += g[t]; }
        } else {
            for (int o = 0; o < hout; ++o) { float* h = H + (size_t)o * kS; const float* a = Z + (size_t)o * kS; for (int t = 0; t < np; ++t) h[t] += a[t]; }
        }
        if (has1x1) {
            for (int o = 0; o < ch; ++o) { float* x = Xout + (size_t)o * kS; const float b = b1[(size_t)o]; for (int t = 0; t < np; ++t) x[t] = b; }
            convAccum(Xout, w1.data(), Z, kS, 0, 1, 0, bott, ch, np);
        } else {
            for (int o = 0; o < ch; ++o) { float* x = Xout + (size_t)o * kS; const float* a = Z + (size_t)o * kS; for (int t = 0; t < np; ++t) x[t] = a[t]; }
        }
        for (int o = 0; o < ch; ++o) { float* x = Xout + (size_t)o * kS; const float* r = X + (size_t)o * kS; for (int t = 0; t < np; ++t) x[t] += r[t]; }
        wp += n;
    }
};

class LayerArray {
public:
    int inCh = 1, ch = 1, cc = 1, hout = 1, headOut = 1;
    int headK = 1;                          // head rechannel kernel size (taps over the last headK head samples)
    std::vector<float> wr, whd, bhd, hbuf;  // hbuf: [hout][headK-1 + kS] head history + current block
    bool headBias = false;
    std::vector<WLayer> layers;
    std::vector<float> xa, xb, H, Hout, Z, G;

    void alloc() {
        xa.assign((size_t)ch * kS, 0.0f); xb = xa;
        H.assign((size_t)hout * kS, 0.0f); Hout.assign((size_t)headOut * kS, 0.0f);
        if (headK > 1) hbuf.assign((size_t)hout * (headK - 1 + kS), 0.0f);
        int maxMid = 1, maxG = 1;
        for (auto& l : layers) { l.alloc(); maxMid = std::max(maxMid, l.mid); maxG = std::max(maxG, l.hout); }
        Z.assign((size_t)maxMid * kS, 0.0f); G.assign((size_t)maxG * kS, 0.0f);
    }
    // Returns the residual stream (ch rows); the head output is left in Hout.
    const float* run(const float* X, const float* C, const float* Hprev, int n) {
        const int np = (n + kTile - 1) & ~(kTile - 1);
        std::fill(xa.begin(), xa.end(), 0.0f);
        convAccum(xa.data(), wr.data(), X, kS, 0, 1, 0, inCh, ch, np);
        if (Hprev) std::memcpy(H.data(), Hprev, sizeof(float) * (size_t)hout * kS);
        else std::fill(H.begin(), H.end(), 0.0f);
        float* cur = xa.data(); float* nxt = xb.data();
        for (auto& l : layers) { l.run(cur, C, nxt, H.data(), Z.data(), G.data(), n); std::swap(cur, nxt); }
        for (int o = 0; o < headOut; ++o) {
            float* h = Hout.data() + (size_t)o * kS; const float b = headBias ? bhd[(size_t)o] : 0.0f;
            for (int t = 0; t < np; ++t) h[t] = b;
        }
        if (headK == 1) {
            convAccum(Hout.data(), whd.data(), H.data(), kS, 0, 1, 0, hout, headOut, np);
        } else {
            const int hist = headK - 1, HB = hist + kS;
            for (int c = 0; c < hout; ++c) std::memcpy(hbuf.data() + (size_t)c * HB + hist, H.data() + (size_t)c * kS, sizeof(float) * (size_t)n);
            convAccum(Hout.data(), whd.data(), hbuf.data(), HB, hist, headK, 1, hout, headOut, np);
            for (int c = 0; c < hout; ++c) { float* r = hbuf.data() + (size_t)c * HB; std::memmove(r, r + n, sizeof(float) * (size_t)hist); }
        }
        return cur;
    }
};

class WaveNet : public Net {
public:
    std::vector<LayerArray> arrays;
    float headScale = 1.0f;
    float inb[kS] = {};

    void process(const float* in, float* out, int n) override {
        ScopedFlushDenormals ftz;
        while (n > 0) {
            const int m = std::min(n, kS);
            std::memcpy(inb, in, sizeof(float) * (size_t)m);
            std::memset(inb + m, 0, sizeof(float) * (size_t)(kS - m));
            const float* x = inb; const float* hprev = nullptr;
            for (auto& a : arrays) { x = a.run(x, inb, hprev, m); hprev = a.Hout.data(); }
            const float* y = hprev;
            for (int t = 0; t < m; ++t) out[t] = headScale * y[t];
            in += m; out += m; n -= m;
        }
    }
};

// ---- LSTM ---------------------------------------------------------------
class Lstm : public Net {
public:
    struct Cell { int in = 1; std::vector<float> W, b, h, c; };   // W: [4H][in + H], gate rows i, f, g, o
    int H = 0;
    std::vector<Cell> cells;
    std::vector<float> headW; float headB = 0;
    void process(const float* in, float* out, int n) override {
        ScopedFlushDenormals ftz;
        float z[4 * 256];
        for (int s = 0; s < n; ++s) {
            float x[256]; x[0] = in[s];
            int xin = 1;
            for (auto& cell : cells) {
                const int stride = cell.in + H;
                for (int r = 0; r < 4 * H; ++r) {
                    const float* w = cell.W.data() + (size_t)r * stride;
                    float a = cell.b[(size_t)r];
                    for (int i = 0; i < cell.in; ++i) a += w[i] * x[i];
                    for (int i = 0; i < H; ++i) a += w[cell.in + i] * cell.h[(size_t)i];
                    z[r] = a;
                }
                for (int k = 0; k < H; ++k) {
                    const float ig = fastSigmoid(z[k]), fg = fastSigmoid(z[H + k]), gg = fastTanh(z[2 * H + k]), og = fastSigmoid(z[3 * H + k]);
                    const float c = fg * cell.c[(size_t)k] + ig * gg;
                    cell.c[(size_t)k] = c; cell.h[(size_t)k] = og * fastTanh(c);
                }
                for (int k = 0; k < H; ++k) x[k] = cell.h[(size_t)k];
                xin = H;
            }
            float y = headB;
            for (int k = 0; k < xin; ++k) y += headW[(size_t)k] * x[k];
            out[s] = y;
        }
    }
};

// ---- Linear (FIR) -------------------------------------------------------
class Linear : public Net {
public:
    std::vector<float> w;                   // w[k] multiplies x[t - k]
    float bias = 0;
    std::vector<float> hist;                // last (R - 1) inputs, newest last
    void process(const float* in, float* out, int n) override {
        const int R = (int)w.size();
        std::vector<float>& buf = scratch;
        buf.resize((size_t)(R - 1 + n));
        std::memcpy(buf.data(), hist.data(), sizeof(float) * (size_t)(R - 1));
        std::memcpy(buf.data() + R - 1, in, sizeof(float) * (size_t)n);
        for (int t = 0; t < n; ++t) {
            float a = bias;
            const float* x = buf.data() + t + R - 1;
            for (int k = 0; k < R; ++k) a += w[(size_t)k] * x[-k];
            out[t] = a;
        }
        std::memcpy(hist.data(), buf.data() + n, sizeof(float) * (size_t)(R - 1));
    }
    std::vector<float> scratch;             // reserved at load so process() does not allocate for n <= kScratchN
    static constexpr int kScratchN = 8192;
};

// ---- loading ------------------------------------------------------------
namespace detail {
inline bool fail(std::string& err, const std::string& m) { err = m; return false; }
inline bool filmActive(const Json& c) {
    static const char* names[] = { "conv_pre_film", "conv_post_film", "input_mixin_pre_film", "input_mixin_post_film",
                                   "activation_pre_film", "activation_post_film", "layer1x1_post_film", "head1x1_post_film" };
    for (auto* n : names) if (c.has(n) && c[n].isObj() && c[n]["active"].boolean(false)) return true;
    return false;
}
// A per-layer value that may be given once or as a list.
inline const Json* pick(const Json& j, size_t i, Json& tmp) {
    if (j.isArr()) { if (i >= j.size()) return nullptr; tmp = j.at(i); return &tmp; }
    return &j;
}
inline const Json& either(const Json& c, const char* a, const char* b) { return c.has(a) ? c[a] : c[b]; }
} // namespace detail

inline bool buildWaveNet(const Json& cfg, const std::vector<float>& weights, std::unique_ptr<Net>& out, std::string& err) {
    using namespace detail;
    if (!cfg.isObj() || !cfg["layers"].isArr() || cfg["layers"].size() == 0) return fail(err, "WaveNet config has no layers");
    if (cfg.has("condition_dsp") && !cfg["condition_dsp"].isNull()) return fail(err, "WaveNet with condition_dsp is not supported");
    if (cfg.has("head") && !cfg["head"].isNull()) return fail(err, "WaveNet with a head block is not supported");

    auto wn = std::make_unique<WaveNet>();
    Weights wr(weights);
    int rf = 1, prevHeadOut = -1;
    const Json& L = cfg["layers"];
    for (size_t ai = 0; ai < L.size(); ++ai) {
        const Json c = L.at(ai);
        LayerArray la;
        la.inCh = c["input_size"].integer(1); la.ch = c["channels"].integer(0); la.cc = c["condition_size"].integer(1);
        if (la.cc != 1) return fail(err, "WaveNet condition_size != 1 is not supported");
        if (la.ch <= 0 || la.inCh <= 0) return fail(err, "bad channel counts");
        const int bott = c.has("bottleneck") ? c["bottleneck"].integer(la.ch) : la.ch;
        if (c["groups_input"].integer(1) != 1 || c["groups_input_mixin"].integer(1) != 1) return fail(err, "grouped convolutions are not supported");
        if (filmActive(c) || (c.has("film_params") && c["film_params"].isObj() && filmActive(c["film_params"]))) return fail(err, "FiLM is not supported");
        if (c.has("slimmable") && !c["slimmable"].isNull()) return fail(err, "slimmable WaveNets are not supported");
        if (c.has("packing") && !c["packing"].isNull()) return fail(err, "packed WaveNets are not supported");

        // head rechannel (new: "head" object; old: head_size / head_bias)
        int headKernel = 1; bool headBias = false;
        if (c["head"].isObj()) { la.headOut = c["head"]["out_channels"].integer(1); headKernel = c["head"]["kernel_size"].integer(1); headBias = c["head"]["bias"].boolean(false); }
        else { la.headOut = c["head_size"].integer(1); headBias = c["head_bias"].boolean(false); }
        if (headKernel < 1 || headKernel > 4096) return fail(err, "bad head kernel_size");
        la.headK = headKernel; la.headBias = headBias;

        const Json& dil = c["dilations"];
        if (!dil.isArr() || dil.size() == 0) return fail(err, "layer array has no dilations");
        const size_t nl = dil.size();
        const Json& ks = either(c, "kernel_sizes", "kernel_size");

        const Json& l1 = either(c, "layer1x1", "layer_1x1_config");
        const Json& h1 = either(c, "head1x1", "head_1x1_config");
        const bool has1x1 = l1.isObj() ? l1["active"].boolean(true) : true;
        const bool hasH1 = h1.isObj() ? h1["active"].boolean(false) : false;
        if ((l1.isObj() && l1["groups"].integer(1) != 1) || (h1.isObj() && hasH1 && h1["groups"].integer(1) != 1)) return fail(err, "grouped 1x1 convolutions are not supported");
        const int h1out = hasH1 ? h1["out_channels"].integer(bott) : bott;
        if (!has1x1 && bott != la.ch) return fail(err, "layer1x1 off needs bottleneck == channels");

        la.hout = h1out;
        if (prevHeadOut >= 0 && prevHeadOut != la.hout) return fail(err, "layer array head sizes do not chain");
        if (la.inCh != (ai == 0 ? 1 : wn->arrays.back().ch)) return fail(err, "layer array input_size does not match the previous array");

        // the first array's rechannel
        wr.take(la.wr, (size_t)la.ch * la.inCh);

        for (size_t li = 0; li < nl; ++li) {
            WLayer l; Json tmp;
            l.ch = la.ch; l.bott = bott; l.cc = la.cc; l.dil = dil.at(li).integer(1);
            const Json* k = pick(ks, li, tmp); if (!k) return fail(err, "kernel_sizes shorter than dilations"); l.K = k->integer(1);
            if (l.K < 1 || l.dil < 1) return fail(err, "bad kernel size or dilation");

            // activation: old style (activation + gated) or new (activation + gating_mode + secondary_activation)
            Json t1, t2, t3;
            const Json* ap = pick(c["activation"], li, t1);
            if (!ap) return fail(err, "activation list shorter than dilations");
            std::string gm = "none";
            if (c.has("gating_mode")) { const Json* g = pick(c["gating_mode"], li, t2); if (g && g->isStr()) gm = g->s; }
            else if (c["gated"].boolean(false)) gm = "gated";
            if (!parseActivation(*ap, l.prim, err)) return false;
            if (gm == "gated" || gm == "blended") {
                l.gating = gm == "gated" ? WLayer::Gated : WLayer::Blended;
                const Json* sp = c.has("secondary_activation") ? pick(c["secondary_activation"], li, t3) : nullptr;
                if (sp && !sp->isNull()) { if (!parseActivation(*sp, l.sec, err)) return false; }
                else l.sec.t = Act::Sigmoid;
            } else if (gm != "none") return fail(err, "unknown gating_mode '" + gm + "'");
            l.mid = l.gating == WLayer::None ? bott : 2 * bott;
            l.has1x1 = has1x1; l.hasHead1x1 = hasH1; l.hout = h1out;

            // weights: conv (w[o][i][k] then bias), input mixer (no bias), layer1x1 (w, b), head1x1 (w, b)
            std::vector<float> raw;
            wr.take(raw, (size_t)l.mid * l.ch * l.K);
            l.wc.assign(raw.size(), 0.0f);
            for (int o = 0; o < l.mid; ++o) for (int i = 0; i < l.ch; ++i) for (int kk = 0; kk < l.K; ++kk)
                l.wc[((size_t)kk * l.mid + o) * l.ch + i] = raw[((size_t)o * l.ch + i) * l.K + kk];
            wr.take(l.bc, (size_t)l.mid);
            wr.take(l.wm, (size_t)l.mid * l.cc);
            if (has1x1) { wr.take(l.w1, (size_t)l.ch * bott); wr.take(l.b1, (size_t)l.ch); }
            if (hasH1)  { wr.take(l.wh, (size_t)l.hout * bott); wr.take(l.bh, (size_t)l.hout); }
            la.layers.push_back(std::move(l));
            rf += (la.layers.back().K - 1) * la.layers.back().dil;
        }
        { std::vector<float> raw; wr.take(raw, (size_t)la.headOut * la.hout * la.headK);
          la.whd.assign(raw.size(), 0.0f);
          for (int o = 0; o < la.headOut; ++o) for (int i = 0; i < la.hout; ++i) for (int kk = 0; kk < la.headK; ++kk)
              la.whd[((size_t)kk * la.headOut + o) * la.hout + i] = raw[((size_t)o * la.hout + i) * la.headK + kk]; }
        if (headBias) wr.take(la.bhd, (size_t)la.headOut);
        rf += la.headK - 1;
        prevHeadOut = la.headOut;
        la.alloc();
        wn->arrays.push_back(std::move(la));
    }
    if (wn->arrays.back().headOut != 1) return fail(err, "WaveNet output is not mono");
    // the tail: head_scale
    std::vector<float> tail; wr.take(tail, 1);
    if (wr.bad) return fail(err, "too few weights for this WaveNet");
    if (wr.i != weights.size()) return fail(err, "weight count does not match the WaveNet config");
    wn->headScale = tail[0];
    wn->receptiveField = rf;
    out = std::move(wn);
    return true;
}

inline bool buildLstm(const Json& cfg, const std::vector<float>& weights, std::unique_ptr<Net>& out, std::string& err) {
    using namespace detail;
    const int in = cfg["input_size"].integer(1), H = cfg["hidden_size"].integer(0), L = cfg["num_layers"].integer(1);
    if (in != 1) return fail(err, "LSTM input_size != 1 is not supported");
    if (H <= 0 || H > 256 || L <= 0 || L > 8) return fail(err, "LSTM size out of range");
    auto m = std::make_unique<Lstm>(); m->H = H;
    Weights wr(weights);
    for (int l = 0; l < L; ++l) {
        Lstm::Cell c; c.in = l == 0 ? in : H;
        wr.take(c.W, (size_t)4 * H * (c.in + H)); wr.take(c.b, (size_t)4 * H);
        wr.take(c.h, (size_t)H); wr.take(c.c, (size_t)H);
        m->cells.push_back(std::move(c));
    }
    wr.take(m->headW, (size_t)H);
    std::vector<float> hb; wr.take(hb, 1);
    if (wr.bad) return fail(err, "too few weights for this LSTM");
    if (wr.i != weights.size()) return fail(err, "weight count does not match the LSTM config");
    m->headB = hb[0];
    m->receptiveField = 1;
    out = std::move(m);
    return true;
}

inline bool buildLinear(const Json& cfg, const std::vector<float>& weights, std::unique_ptr<Net>& out, std::string& err) {
    using namespace detail;
    const int R = cfg["receptive_field"].integer(0); const bool bias = cfg["bias"].boolean(false);
    if (R < 1 || R > 65536) return fail(err, "Linear receptive_field out of range");
    if (weights.size() != (size_t)R + (bias ? 1 : 0)) return fail(err, "weight count does not match the Linear config");
    auto m = std::make_unique<Linear>();
    m->w.assign(weights.begin(), weights.begin() + R);
    m->bias = bias ? weights[(size_t)R] : 0.0f;
    m->hist.assign((size_t)R - 1 + 1, 0.0f);
    m->scratch.reserve((size_t)(R - 1 + Linear::kScratchN));
    m->receptiveField = R;
    out = std::move(m);
    return true;
}

// ---- Sequential: complete child models run one after the other ------------
class SequentialNet : public Net {
public:
    std::vector<std::unique_ptr<Net>> kids;
    void process(const float* in, float* out, int n) override {
        float a[kS], b[kS];
        while (n > 0) {
            const int m = std::min(n, kS);
            std::memcpy(a, in, sizeof(float) * (size_t)m);
            float* cur = a; float* nxt = b;
            for (auto& k : kids) { k->process(cur, nxt, m); std::swap(cur, nxt); }
            std::memcpy(out, cur, sizeof(float) * (size_t)m);
            in += m; out += m; n -= m;
        }
    }
};

// Build one model (or a container's chosen child) from its JSON. Not real-time safe.
inline std::unique_ptr<Net> buildFromJson(const Json& root, std::string& err, int depth = 0) {
    if (depth > 4) { err = "models nested too deeply"; return nullptr; }
    if (!root.isObj() || !root.has("architecture")) { err = "not a .nam file"; return nullptr; }
    const std::string arch = root["architecture"].str();
    std::unique_ptr<Net> net; bool ok = false;
    if (arch == "SlimmableContainer") {
        // Several sizes of one amp in one file. The MPC is a small CPU, so use the smallest.
        const Json& subs = root["config"]["submodels"];
        if (!subs.isArr() || subs.size() == 0) { err = "container has no models"; return nullptr; }
        size_t pick = 0; double lo = 1e300;
        for (size_t i = 0; i < subs.size(); ++i) { const double mv = subs.at(i)["max_value"].num(1e300); if (mv < lo) { lo = mv; pick = i; } }
        net = buildFromJson(subs.at(pick)["model"], err, depth + 1);
        if (!net) return nullptr;
    } else if (arch == "Sequential") {
        const Json& ms = root["config"]["models"];
        if (!ms.isArr() || ms.size() == 0) { err = "Sequential has no models"; return nullptr; }
        auto seq = std::make_unique<SequentialNet>();
        int rf = 1;
        for (size_t i = 0; i < ms.size(); ++i) {
            auto k = buildFromJson(ms.at(i), err, depth + 1);
            if (!k) return nullptr;
            rf += k->receptiveField - 1;
            if (!seq->kids.empty() && std::fabs(k->sampleRate - seq->kids[0]->sampleRate) > 1) { err = "Sequential sample rates differ"; return nullptr; }
            seq->kids.push_back(std::move(k));
        }
        seq->receptiveField = rf; seq->sampleRate = seq->kids[0]->sampleRate;
        net = std::move(seq);
    } else {
        if (!root.has("weights")) { err = "not a .nam file (no weights)"; return nullptr; }
        std::vector<float> w;
        for (double d : root["weights"].numbers()) w.push_back((float)d);
        for (float f : w) if (!std::isfinite(f)) { err = "non-finite weight"; return nullptr; }
        if (arch == "WaveNet") ok = buildWaveNet(root["config"], w, net, err);
        else if (arch == "LSTM") ok = buildLstm(root["config"], w, net, err);
        else if (arch == "Linear") ok = buildLinear(root["config"], w, net, err);
        else { err = "Unsupported: " + arch; return nullptr; }
        if (!ok) return nullptr;
        net->sampleRate = root.has("sample_rate") && root["sample_rate"].isNum() ? root["sample_rate"].num(48000) : 48000.0;
    }
    net->architecture = arch;
    if (!(net->sampleRate > 1000 && net->sampleRate < 400000)) net->sampleRate = 48000.0;
    return net;
}

// Parse a .nam file's bytes into a ready model (prewarmed). Not real-time safe.
inline std::unique_ptr<Net> loadModel(const char* data, size_t len, std::string& err) {
    Json root;
    if (!JsonParser::parse(data, len, root, err)) { err = "not a .nam file"; return nullptr; }
    auto net = buildFromJson(root, err);
    if (!net) return nullptr;
    if (root.has("sample_rate") && root["sample_rate"].isNum()) net->sampleRate = root["sample_rate"].num(net->sampleRate);
    if (!(net->sampleRate > 1000 && net->sampleRate < 400000)) net->sampleRate = 48000.0;
    const Json& md = root["metadata"];
    if (md.isObj()) {
        if (md.has("loudness") && md["loudness"].isNum()) net->loudness = (float)md["loudness"].num();
        net->name = md["name"].str();
    }
    net->prewarm();
    return net;
}

} // namespace nam
