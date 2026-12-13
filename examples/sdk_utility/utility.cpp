// Utility: gain, pan and stereo width.
#include "mpcs_effect.h"

namespace mpcs::fx {
struct Utility : Dsp {
    float g = 1, pn = 0, width = 1;
    void set(const float* p, const Ctx&) override { g = dbToLin(p[0]); pn = p[1]; width = p[2] / 100.0f; }
    void process(float* L, float* R, int n, const Ctx&) override {
        const float gl = g * (pn <= 0 ? 1.0f : 1.0f - pn), gr = g * (pn >= 0 ? 1.0f : 1.0f + pn);
        for (int i = 0; i < n; ++i) {
            const float m = 0.5f * (L[i] + R[i]), sd = 0.5f * (L[i] - R[i]) * width;
            L[i] = (m + sd) * gl; R[i] = (m - sd) * gr;
        }
    }
};
} // namespace mpcs::fx

MPCS_EFFECT(utility) {
    using namespace mpcs::fx;
    static const EffectDef d{ "mpcsimple.utility", "Simple Utility", "utility", 20,
        { db("GAIN", -24, 24, 0), pan("PAN"), pct("WIDTH", 200, 100) }, dsp<Utility>() };
    return d;
}
