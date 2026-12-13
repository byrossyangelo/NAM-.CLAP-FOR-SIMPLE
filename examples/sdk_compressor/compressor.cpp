// Compressor: feed-forward, stereo-linked peak compressor with a soft knee.
// Its page: the transfer curve with the input level riding it, the gain
// reduction meter, and the settings.
#include "dsp.h"

namespace mpcs::fx {
struct Compressor : Dsp {
    static constexpr float kKnee = 6.0f;
    float thr = -18, rat = 4, atk = 0, rel = 0, makeup = 1, grDb = 0, sr = 44100, relSec = 0.12f;
    LiveLevel in;                            // for the page
    Live<float> gr;
    void prepare(float s) override { grDb = 0; sr = s; }
    void set(const float* p, const Ctx& c) override {
        thr = p[0]; rat = std::fmax(1.0f, p[1]);
        atk = onePoleCoef(p[2], c.sr); rel = onePoleCoef(p[3], c.sr); makeup = dbToLin(p[4]);
        relSec = p[3] * 0.001f;
    }
    // The gain reduction back at rest before it may sleep (QA round 16).
    double tail() const override { return 0.25 + settleSec(relSec); }
    // The gain reduction (dB, >= 0) the curve wants for a level `over` dB past the threshold.
    static float want(float over, float ratio) {
        if (over > kKnee / 2) return over * (1 - 1 / ratio);
        if (over > -kKnee / 2) { const float x = over + kKnee / 2; return (1 - 1 / ratio) * x * x / (2 * kKnee); }
        return 0;
    }
    void process(float* L, float* R, int n, const Ctx&) override {
        float pk = 0, grMax = 0;
        for (int i = 0; i < n; ++i) {
            const float a = std::fmax(std::fabs(L[i]), std::fabs(R[i]));
            pk = std::fmax(pk, a);
            const float w = want(approxLinToDb(a) - thr, rat);         // (cheap log / exp: QA 2026-11-13)
            const float c = w > grDb ? atk : rel;
            grDb = w + (grDb - w) * c;
            if (grDb < 1e-6f) grDb = 0;
            grMax = std::fmax(grMax, grDb);
            const float g = (grDb > 0 ? approxDbToLin(-grDb) : 1.0f) * makeup;
            L[i] *= g; R[i] *= g;
        }
        in.block(pk, n, sr);
        gr = grMax;
    }

    bool hasView() const override { return true; }
    void draw(View& v) override {
        const float t = v.value(0), r = std::fmax(1.0f, v.value(1)), mk = v.value(4);
        const float g = gr;
        char b[32]; std::snprintf(b, sizeof b, "GR %s%.1f dB", g >= 0.05f ? "\xE2\x88\x92" : "", g);
        v.title("Simple Compressor", b);
        // The curve: in (x) and out (y), -60..0 dB.
        const float x0 = 8, y0 = 32, sz = 104;
        auto px = [&](float db) { return x0 + sz * (std::fmin(std::fmax(db, -60.0f), 0.0f) + 60) / 60; };
        auto py = [&](float db) { return y0 + sz - sz * (std::fmin(std::fmax(db, -60.0f), 0.0f) + 60) / 60; };
        v.fill(x0, y0, sz, sz, v.color("inset"));
        for (float d = -48; d < 0; d += 12) {
            v.line(px(d), y0, px(d), y0 + sz, 1, v.color("line"));
            v.line(x0, py(d), x0 + sz, py(d), 1, v.color("line"));
        }
        v.stroke(x0, y0, sz, sz, 1, v.color("line"));
        v.line(px(-60), py(-60), px(0), py(0), 1, v.color("line"));           // 1:1
        v.line(px(t), y0, px(t), y0 + sz, 1, v.color("text-dim"));            // the threshold
        std::vector<float> xy;
        for (float d = -60; d <= 0.01f; d += 1.0f) { xy.push_back(px(d)); xy.push_back(py(d - want(d - t, r) + mk)); }
        v.poly(xy, 2, v.color("accent"));
        const float lv = linToDb(in.shown);
        if (lv > -60) {                                                      // the input, on the curve
            const float ox = px(lv), oy = py(lv - want(lv - t, r) + mk);
            v.fill(ox - 3, oy - 3, 6, 6, v.color("text"));
        }
        // The gain reduction meter (0..24 dB, from the top).
        const float mx = 124, mw = 12;
        v.fill(mx, y0, mw, sz, v.color("inset"));
        v.fill(mx, y0, mw, sz * std::fmin(g / 24.0f, 1.0f), v.color("accent"));
        v.stroke(mx, y0, mw, sz, 1, v.color("line"));
        v.text(mx - 8, y0 + sz + 2, mw + 16, 22, "GR", 16, MPCS_ALIGN_CENTER, v.color("text-dim"));        // The settings.
        for (int i = 0; i < 5; ++i) v.row(144, 30 + i * 26.0f, 172, 26, i);
    }
};
} // namespace mpcs::fx

MPCS_EFFECT(compressor) {
    using namespace mpcs::fx;
    static const EffectDef d{ "mpcsimple.compressor", "Simple Compressor", "compressor", 80,
        { db("THRESH", -60, 0, -18), ratio("RATIO", 1, 20, 4), ms("ATTACK", 0.1f, 100, 10),
          ms("RELEASE", 10, 2000, 120), db("MAKEUP", 0, 24, 0) }, dsp<Compressor>() };
    return d;
}
