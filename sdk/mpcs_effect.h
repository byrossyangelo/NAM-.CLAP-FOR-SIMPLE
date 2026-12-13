// MPC Simple - write an effect as a CLAP plugin with very little code.
//
// An effect (or, with asInstrument(), an instrument for plugin programs) is
// a folder src/fx/<name>/ (instruments: src/instruments/<name>/) holding <name>.cpp (and any other
// .cpp it needs). <name>.cpp describes the effect with MPCS_EFFECT(<name>):
// its id, name, settings and DSP. The build finds every such folder; there
// is no list to edit. This helper turns the description into a complete
// CLAP plugin (params, state, audio ports, remote-controls pages and our
// param-hints extension), so MPC Simple runs it through the same CLAP host
// as a plugin from the card's MPC-Simple/Plugins folder, and the same file builds as a
// standalone .clap.
//
//   #include "mpcs_effect.h"
//   namespace mpcs::fx {
//   struct Gain : Dsp {
//       float g = 1;
//       void set(const float* p, const Ctx&) override { g = dbToLin(p[0]); }
//       void process(float* L, float* R, int n, const Ctx&) override {
//           for (int i = 0; i < n; ++i) { L[i] *= g; R[i] *= g; }
//       }
//   };
//   }
//   MPCS_EFFECT(gain) {
//       using namespace mpcs::fx;
//       static const EffectDef d{ "mpcsimple.gain", "Gain", "utility", 100,
//           { db("GAIN", -24, 24, 0) }, dsp<Gain>() };
//       return d;
//   }
//
// Threading: prepare() runs when the plugin is activated (allocate here);
// set() and process() run on the audio thread and must not allocate. set()
// is called before process() whenever a setting, the tempo or the sample
// rate changed.
//
// A page of its own (optional; README.md, "A Page of Its Own"): override
// hasView() / draw(View&). draw() runs on the UI thread while process()
// runs on the audio thread, so what the page shows live (a meter) goes
// through Live<> members (LiveLevel, LiveHistory); the settings come from
// View::value(), never from set()'s copies.
#pragma once
#include <clap/clap.h>
#include "mpcs_fx_ext.h"
#include "mpcs_screen_ext.h"
#include "mpcs_pads_ext.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mpcs::fx {

struct Ctx {
    float sr = 44100.0f; double bpm = 120.0;
    // Sidechain receivers (see EffectDef::sidechain): the bus's audio for
    // this process() call, the same length as L/R; null = silence.
    const float* scL = nullptr; const float* scR = nullptr;
    // The song, at this process() call's first frame: playing = the
    // sequence runs; beat = quarter notes from its start (it jumps back
    // where the sequence loops); a bar is barBeats quarter notes (4/4: 4,
    // 6/8: 3). Stopped: playing false, beat where it stopped. A synced
    // effect locks to it while playing (phaseAt) and runs free when not.
    bool playing = false; double beat = 0; double barBeats = 4;
    // Quarter notes at frame i of this call.
    double beatAt(int i) const { return beat + i * bpm / 60.0 / sr; }
    // Where a cycle of `beats` quarter notes stands at frame i (0..1), cycles
    // counted from the sequence's start, so they line up with its bars.
    double phaseAt(int i, double beats) const {
        if (beats <= 0) return 0;
        const double c = beatAt(i) / beats;
        return c - std::floor(c);
    }
    // The same as a cycle number and the phase in it. (QA round 14: a hair
    // under a whole cycle - the host's beat time is rounded to 2^-31 beats -
    // is the next one, so a cycle that begins on a frame begins there
    // wherever the host's blocks begin; for S&H / Random a new cycle is a new level.)
    long long cycleAt(int i, double beats, double& phase) const {
        if (beats <= 0) { phase = 0; return 0; }
        const double c = beatAt(i) / beats, k = std::floor(c + 1e-8);
        phase = std::min(1.0, std::max(0.0, c - k));
        return (long long)k;
    }
};

struct View;
struct Pads;

class Dsp {
public:
    virtual ~Dsp() = default;
    virtual void prepare(float /*sr*/) {}
    virtual void set(const float* p, const Ctx& c) = 0;     // p = settings in their units, in list order
    // Effects: process L/R in place. Instruments: L/R arrive silent; add
    // the sound to them. Notes come between process() calls, at their time.
    virtual void process(float* L, float* R, int n, const Ctx& c) = 0;
    virtual void noteOn(int /*key*/, float /*velocity 0..1*/) {}
    virtual void noteOff(int /*key*/) {}
    virtual void allNotesOff() {}
    // A held note's pressure 0..1 (a page that plays the pads: EffectDef::pads). Audio thread.
    virtual void notePressure(int /*key*/, float /*pressure*/) {}
    // How long it may still sound after its input goes silent and its output
    // goes quiet (seconds; INFINITY = it may always sound again). The host
    // stops running an effect whose input is silent once its output has
    // stayed quiet this long (CLAP tail). A delay: its delay time. Audio thread.
    virtual double tail() const { return 0.25; }
    // Its page (UI thread): 320 x 160, drawn whole each time.
    virtual bool hasView() const { return false; }
    virtual void draw(View&) {}
    // A page that plays the pads (EffectDef::pads; mpcs_pads_ext.h). UI thread.
    // A pad while the page shows (what: MPCS_PAD_DOWN / _PRESSURE / _UP); the
    // sound side gets it as noteOn / notePressure / noteOff in every copy.
    virtual void pad(Pads&, int /*pad 0..127*/, int /*what*/, float /*value*/) {}
    // SHIFT + F1 (key 0) / SHIFT + F3 (key 1): its label and the actions it
    // takes (MPCS_KEY_* bits; 0 = not used), and one of them used.
    virtual uint32_t keyInfo(int /*key*/, std::string& /*label*/) { return 0; }
    virtual void key(Pads&, int /*key*/, int /*action*/) {}
};

// A value the audio thread writes and the page reads.
template <class T> struct Live {
    std::atomic<T> v{};
    Live& operator=(T x) { v.store(x, std::memory_order_relaxed); return *this; }
    operator T() const { return v.load(std::memory_order_relaxed); }
};


// How a setting reads and turns. The value is stored in these units.
enum class Unit : uint8_t { Db, Hz, Ms, Pct, Ratio, Pan, Choice, Int, Q, Plain };

struct ParamDef {
    std::string name;
    float lo, hi, def;
    Unit unit;
    bool log = false;                       // knob travel on a log curve
    std::vector<std::string> choices;       // Choice
    std::string module;                     // group path ("Low", "Filter/Env"), optional
    double step = 0;                        // one encoder detent in units (0 = by unit)
    std::function<std::string(float)> fmt = {};   // own wording (else by unit)
    bool smooth = true;                     // a change glides (~10 ms) instead of jumping; false: the effect glides it itself
};

struct PageDef { std::string name; std::vector<int> params; };   // indexes into params

// A factory preset: its name, a CLAP preset feature
// ("bass", "lead", "pad", "keys"...), and the settings it changes (param
// index -> value in units); the rest stay at their defaults. Offered to a
// host through CLAP preset discovery (built into the plugin) and loaded with
// preset-load (load key = its index).
struct PresetDef { std::string name, feature; std::vector<std::pair<int, float>> values; };

struct EffectDef {
    std::string id;                         // "mpcsimple.reverb": never change it (saved in projects)
    std::string name;                       // "Reverb"
    std::string feature;                    // a CLAP feature: "reverb", "delay", "equalizer"...
    int order;                              // place in the EFFECT list
    std::vector<ParamDef> params;           // param id = index: never reorder, only append
    std::function<std::unique_ptr<Dsp>()> make;
    std::function<std::string(const float*)> summary = {};   // slot-list text, optional
    // A setting's text that depends on the others (all the settings, the
    // one asked for at p[id]); "" = its own wording. Optional.
    std::function<std::string(int id, const float* p)> textWith = {};
    std::vector<PageDef> pages = {};        // optional; else MPC Simple groups by module
    std::vector<int> cursor = {};           // its page's cursor walk (indexes into params); empty = the pages' order
    std::string version = "1.0.0";
    bool instrument = false;                // an instrument: notes in, sound out (see asInstrument)
    // A sidechain bus effect (mpcs_fx_ext.h): MPCS_SIDECHAIN_SEND passes its
    // audio through to the bus, MPCS_SIDECHAIN_RECEIVE hears the bus in
    // Ctx::scL / scR. busParam = the setting that picks the bus (1 = first).
    uint32_t sidechain = 0;
    int busParam = -1;
    std::vector<PresetDef> presets = {};    // factory presets, optional (in their list order)
    // Its page plays the pads (mpcs_pads_ext.h): a note input port, the pads
    // as notes + pressure while the page shows, pad lights, SHIFT + F1 / F3.
    bool pads = false;
};
inline EffectDef asSidechain(EffectDef d, uint32_t role, int busParam) { d.sidechain = role; d.busParam = busParam; return d; }

template <class D> std::function<std::unique_ptr<Dsp>()> dsp() { return [] { return std::make_unique<D>(); }; }
// An instrument for plugin programs: a note input port and no audio input.
inline EffectDef asInstrument(EffectDef d) { d.instrument = true; return d; }
// An effect whose page plays the pads (Dsp::pad, keyInfo, key; notes + pressure).
inline EffectDef withPads(EffectDef d) { d.pads = true; return d; }

// What a page that plays the pads asks of MPC Simple (mpcs_host_pads_t). UI thread.
struct Pads {
    const clap_host_t* h = nullptr; const mpcs_host_pads_t* p = nullptr;
    // Light pad 0..127 0xRRGGBB (0 off; MPCS_PAD_LIGHT_HOST: as MPC Simple would).
    void light(int pad, uint32_t rgb) const { if (p && p->set_light) p->set_light(h, (uint32_t)pad, rgb); }
    double value(int param) const { return p && p->value ? p->value(h, (clap_id)param) : 0.0; }
    // Change a setting as the user would (saved, UNDO, every copy).
    void setValue(int param, double v) const { if (p && p->set_value) p->set_value(h, (clap_id)param, v); }
    // The knobs to section (remote-controls page) `s`.
    void showSection(int s) const { if (p && p->show_section) p->show_section(h, (uint32_t)s); }
    // Its page drawn again soon (mpcs_host_screen_t::request_redraw).
    void redraw() const {
        const auto* sc = h && h->get_extension ? static_cast<const mpcs_host_screen_t*>(h->get_extension(h, MPCS_EXT_SCREEN_HOST)) : nullptr;
        if (sc && sc->request_redraw) sc->request_redraw(h);
    }
};

// ---- settings ----
inline ParamDef db(const char* n, float lo, float hi, float d)  { return { n, lo, hi, d, Unit::Db }; }
inline ParamDef hz(const char* n, float lo, float hi, float d)  { return { n, lo, hi, d, Unit::Hz, true }; }
inline ParamDef ms(const char* n, float lo, float hi, float d)  { return { n, lo, hi, d, Unit::Ms, true }; }
inline ParamDef pct(const char* n, float hi, float d)           { return { n, 0, hi, d, Unit::Pct }; }
inline ParamDef q(const char* n, float lo, float hi, float d)   { return { n, lo, hi, d, Unit::Q, true }; }
inline ParamDef ratio(const char* n, float lo, float hi, float d) { return { n, lo, hi, d, Unit::Ratio }; }
inline ParamDef pan(const char* n)                              { return { n, -1, 1, 0, Unit::Pan }; }
inline ParamDef integer(const char* n, int lo, int hi, int d)   { return { n, (float)lo, (float)hi, (float)d, Unit::Int }; }
inline ParamDef choice(const char* n, std::vector<std::string> c, int d) {
    ParamDef p{ n, 0, (float)c.size() - 1, (float)d, Unit::Choice }; p.choices = std::move(c); return p;
}
inline ParamDef inModule(ParamDef p, const char* module) { p.module = module; return p; }
inline ParamDef withStep(ParamDef p, double step) { p.step = step; return p; }
inline ParamDef withText(ParamDef p, std::function<std::string(float)> f) { p.fmt = std::move(f); return p; }

// ---- reading a setting ----
inline bool stepped(const ParamDef& q) { return q.unit == Unit::Choice || q.unit == Unit::Int; }
// A setting that glides to a new value (the SDK steps it every 32 frames):
// not a choice, a whole number, or a stock list / switch (a 0..1 Plain
// setting in a few steps), nor one the effect glides itself.
inline bool smooths(const ParamDef& q) { return q.smooth && !stepped(q) && (q.unit != Unit::Plain || q.step <= 0.01 + 1e-9); }
inline float clampTo(const ParamDef& q, float v) {
    v = std::fmin(std::fmax(v, q.lo), q.hi);
    return stepped(q) ? std::round(v) : v;
}
// One encoder detent in the setting's units (0 = the host's default).
inline double detent(const ParamDef& q) {
    if (q.step > 0) return q.step;
    switch (q.unit) {
        case Unit::Db: case Unit::Ratio: return 0.5;
        case Unit::Pan: return 0.02;
        case Unit::Pct: return 1.0;
        default: return 0.0;
    }
}
inline std::string text(const ParamDef& q, float v) {
    if (q.fmt) return q.fmt(clampTo(q, v));
    char b[48];
    switch (q.unit) {
        case Unit::Choice: { const int i = (int)clampTo(q, v); return i >= 0 && i < (int)q.choices.size() ? q.choices[(size_t)i] : ""; }
        case Unit::Int:    std::snprintf(b, sizeof b, "%d", (int)std::lround(v)); return b;
        case Unit::Db:     if (std::fabs(v) < 0.05f) return "0.0 dB";
                           std::snprintf(b, sizeof b, "%+.1f dB", v); return b;
        case Unit::Hz:     if (v >= 1000) std::snprintf(b, sizeof b, "%.1f kHz", v / 1000);
                           else if (v < 10) std::snprintf(b, sizeof b, "%.2f Hz", v);
                           else std::snprintf(b, sizeof b, "%d Hz", (int)std::lround(v));
                           return b;
        case Unit::Ms:     if (v >= 1000) std::snprintf(b, sizeof b, "%.2f s", v / 1000);
                           else if (v < 10) std::snprintf(b, sizeof b, "%.1f ms", v);
                           else std::snprintf(b, sizeof b, "%d ms", (int)std::lround(v));
                           return b;
        case Unit::Pct:    std::snprintf(b, sizeof b, "%d%%", (int)std::lround(v)); return b;
        case Unit::Ratio:  std::snprintf(b, sizeof b, "%.1f:1", v); return b;
        case Unit::Q:      std::snprintf(b, sizeof b, "%.2f", v); return b;
        case Unit::Pan: {
            const int n = (int)std::lround(v * 50);
            if (n == 0) return "C";
            std::snprintf(b, sizeof b, "%c%d", n < 0 ? 'L' : 'R', std::abs(n)); return b;
        }
        case Unit::Plain:  std::snprintf(b, sizeof b, "%.2f", v); return b;
    }
    return "";
}

// ---- a page (Dsp::draw) ----
// What a page draws with: MPC Simple's helpers (mpcs_screen_ext.h) in
// page pixels, colors 0xAARRGGBB from color(), text at 16 / 18 / 22 / 28 px.
struct View {
    static constexpr float W = 320, H = 160;
    static constexpr float kTitleH = 26;    // the title row (the page's own)
    mpcs_canvas_t* canvas; const mpcs_host_screen_t* host;
    const EffectDef* def;
    Pads* pads = nullptr;                   // a page that plays the pads: its lights (else null)
    int section = 0;                        // the current section (remote-controls page)
    int cursor = -1;                        // the setting under the cursor (-1: none)
    bool editing = false;                   // ... being edited

    // A setting as the knobs show it now (no host: its default).
    float value(int param) const {
        if (param < 0 || param >= (int)def->params.size()) return 0;
        return host ? clampTo(def->params[(size_t)param], (float)host->value(canvas, (clap_id)param)) : def->params[(size_t)param].def;
    }
    std::string valueText(int param) const { return param >= 0 && param < (int)def->params.size() ? fx::text(def->params[(size_t)param], value(param)) : ""; }
    uint32_t color(const char* name) const { return host ? host->color(canvas, name) : 0xFFFFFFFFu; }
    void fill(float x, float y, float w, float h, uint32_t c) const { if (host) host->fill_rect(canvas, x, y, w, h, c); }
    void stroke(float x, float y, float w, float h, float lw, uint32_t c) const { if (host) host->stroke_rect(canvas, x, y, w, h, lw, c); }
    void line(float x0, float y0, float x1, float y1, float lw, uint32_t c) const { if (host) host->line(canvas, x0, y0, x1, y1, lw, c); }
    void poly(const std::vector<float>& xy, float lw, uint32_t c) const { if (host && xy.size() >= 4) host->polyline(canvas, xy.data(), (uint32_t)(xy.size() / 2), lw, c); }
    void text(float x, float y, float w, float h, const std::string& s, int px, int align, uint32_t c) const {
        if (host) host->text(canvas, x, y, w, h, s.c_str(), (uint32_t)px, (uint32_t)align, c);
    }
    void meter(float x, float y, float w, float h, float level, float hold, bool vertical) const {
        if (host) host->meter(canvas, x, y, w, h, level, hold, vertical);
    }
    // A color, see-through (a = 0..1).
    static uint32_t alpha(uint32_t c, float a) { return (c & 0x00FFFFFFu) | ((uint32_t)std::lround(std::fmin(std::fmax(a, 0.0f), 1.0f) * ((c >> 24) & 0xFF)) << 24); }

    // The house pieces.
    // The title row: the name on the left, `right` (a live reading) on the right.
    void title(const std::string& name, const std::string& right = "") const {
        text(8, 0, W - 16, kTitleH, name, 22, MPCS_ALIGN_LEFT, color("text"));
        if (!right.empty()) text(W / 2, 0, W / 2 - 8, kTitleH, right, 18, MPCS_ALIGN_RIGHT, color("text-dim"));
    }
    // A setting as a field: its name over its value. The cursor's has the
    // focus bar; while it's edited it's filled (as every field is).
    void field(float x, float y, float w, float h, int param, const std::string& label = "", bool dim = false) const {
        const bool on = cursor == param, ed = on && editing;
        if (ed) fill(x, y + 2, w, h - 4, color("accent"));
        else if (on) fill(x, y + 2, 4, h - 4, color("accent"));
        const std::string name = label.empty() && param >= 0 && param < (int)def->params.size() ? def->params[(size_t)param].name : label;
        text(x + 8, y + 2, w - 10, h / 2 - 2, name, 16, MPCS_ALIGN_LEFT, ed ? alpha(color("on-accent"), 0.7f) : color("text-dim"));
        text(x + 8, y + h / 2, w - 10, h / 2 - 2, valueText(param), 18, MPCS_ALIGN_LEFT,
             ed ? color("on-accent") : on ? color("accent") : dim ? color("text-dim") : color("text"));
    }
    // A setting as a list row: its name on the left, its value on the right.
    void row(float x, float y, float w, float h, int param, const std::string& label = "", bool dim = false) const {
        const bool on = cursor == param, ed = on && editing;
        if (ed) fill(x, y + 2, w, h - 4, color("accent"));
        else if (on) fill(x, y + 2, 4, h - 4, color("accent"));
        const std::string name = label.empty() && param >= 0 && param < (int)def->params.size() ? def->params[(size_t)param].name : label;
        text(x + 8, y, w * 0.55f - 8, h, name, 16, MPCS_ALIGN_LEFT, ed ? alpha(color("on-accent"), 0.7f) : color("text-dim"));
        text(x + w * 0.55f, y, w * 0.45f - 4, h, valueText(param), 18, MPCS_ALIGN_RIGHT,
             ed ? color("on-accent") : on ? color("accent") : dim ? color("text-dim") : color("text"));
    }
    // A circle's outline (r px), from line segments.
    void circle(float cx, float cy, float r, float lw, uint32_t c) const {
        std::vector<float> xy;
        for (int i = 0; i <= 16; ++i) { const float a = 6.2831853f * (float)i / 16; xy.push_back(cx + r * std::cos(a)); xy.push_back(cy + r * std::sin(a)); }
        poly(xy, lw, c);
    }
};

// A meter's peak hold as MPC Simple's meters do it: held 0.4 s, then falling.
// Kept by the page (UI thread).
struct PeakHold {
    float peak = 0;
    std::chrono::steady_clock::time_point at{};
    float operator()(float level) {
        const auto now = std::chrono::steady_clock::now();
        const float held = std::chrono::duration<float>(now - at).count();
        const float hold = held <= 0.4f ? peak : peak * std::pow(0.02f, held - 0.4f);   // then ~34 dB a second
        if (level >= hold) { peak = level; at = now; return level; }
        return hold;
    }
};

// A level the audio thread meters for a page: the block's peak, falling back
// slowly between blocks so the page (30 draws a second) sees every peak.
struct LiveLevel {
    float pk = 0;                           // (audio thread)
    Live<float> shown;
    void block(float peak, int n, float sr) {
        pk = std::fmax(peak, pk * std::exp(-(float)n / (0.05f * sr)));   // 50 ms fall
        shown = pk;
    }
};

// A page's history: N buckets of two values (e.g. a level and the gain
// reduction), each `bucketSec` long, the newest at head - 1. Audio thread
// writes, the page reads.
template <int N> struct LiveHistory {
    Live<float> a[N], b[N];
    Live<int> head;
    float ma = 0, mb = 0; int left = 0;     // (audio thread) the bucket being filled
    void add(float va, float vb, int n, float sr, float bucketSec) {
        ma = std::fmax(ma, va); mb = std::fmax(mb, vb);
        if ((left -= n) > 0) return;
        const int h = head;
        a[h] = ma; b[h] = mb;
        head = (h + 1) % N;
        ma = mb = 0; left = (int)(bucketSec * sr);
    }
    // k = 0: the oldest .. N - 1: the newest.
    float oldA(int k) const { return a[(head + k) % N]; }
    float oldB(int k) const { return b[(head + k) % N]; }
};

// ---- DSP helpers ----
constexpr float kPi = 3.14159265358979f;
inline float dbToLin(float db) { return std::pow(10.0f, db / 20.0f); }
inline float linToDb(float g) { return 20.0f * std::log10(std::fmax(g, 1e-9f)); }
inline float onePoleCoef(float msec, float sr) { return msec <= 0 ? 0.0f : std::exp(-1.0f / (msec * 0.001f * sr)); }
inline float mix(float dry, float wet, float m) { return dry + (wet - dry) * m; }
// For tail(): how long a one-pole state with time constant `tauSec` takes to
// come to rest - 7 time constants (60 dB: a 40 dB gain reduction within
// 0.04 dB); more for a level set against a floor: 10 for a normalized
// follower (what is left of it under -60 dB), 16 for a transient designer's
// envelopes (under 1% of their 1e-5 floor: a ratio of them sets the gain).
// (QA round 16: the host stops running an effect once its output has been
// quiet for tail(); a compressor's, gate's or follower's state frozen before
// it came to rest started the next sound at the old gain.)
inline double settleSec(double tauSec, double nepers = 7.0) { return tauSec > 0 ? tauSec * nepers : 0.0; }

// The CLAP plugin for an effect (used by the built-in factory and by
// standalone .clap builds).
const clap_plugin_t* createPlugin(const EffectDef& def, const clap_plugin_descriptor_t* desc, const clap_host_t* host);

// Every effect compiled in, in no particular order (generated by the build).
const std::vector<const EffectDef*>& builtinEffects();
// A plugin factory over builtinEffects().
const clap_plugin_factory_t* builtinFactory();
// CLAP preset discovery over builtinEffects()' factory presets: a provider
// for each effect that has some, its presets in a PLUGIN location.
const clap_preset_discovery_factory_t* builtinPresetFactory();

} // namespace mpcs::fx

#define MPCS_EFFECT(name) const ::mpcs::fx::EffectDef& mpcs_effect_##name()
