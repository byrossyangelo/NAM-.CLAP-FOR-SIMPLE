// MPC Simple - the stock copies' pages: MPC OS's effect windows (MPC Live /
// X / One) in our look: the theme's colors, graphics like EQ curves where they help.
//   box()    an AIR window's "slider box": the name over a big value, a level
//            bar down its right edge; a switch fills `good` when on; a list
//            has no bar.
//   dial()   a Classic faceplate's knob: an arc over the travel, the name and
//            value beside it.
//   curve()  a response over 20 Hz .. 20 kHz (log), dB up the side.
// The cursor shows as everywhere: an accent bar, filled while it's edited.
#pragma once
#include "mpcs_effect.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace mpcs::fx::page {

// A setting's text as the knobs show it (the effect's textWith first).
inline std::string valueText(const View& v, int p) {
    if (v.def->textWith) {
        std::vector<float> all(v.def->params.size());
        for (size_t i = 0; i < all.size(); ++i) all[i] = v.value((int)i);
        if (std::string s = v.def->textWith(p, all.data()); !s.empty()) return s;
    }
    return v.valueText(p);
}
// Where a setting sits on its travel, 0..1.
inline float pos(const View& v, int p) {
    if (p < 0 || p >= (int)v.def->params.size()) return 0;
    const ParamDef& q = v.def->params[(size_t)p];
    const float x = v.value(p);
    if (q.hi <= q.lo) return 0;
    if (q.log && q.lo > 0) return std::log(x / q.lo) / std::log(q.hi / q.lo);
    return std::clamp((x - q.lo) / (q.hi - q.lo), 0.0f, 1.0f);
}
// A switch: two choices (Off / On); a list: more than two, in steps; 0 =
// continuous.
inline int choices(const View& v, int p) {
    const ParamDef& q = v.def->params[(size_t)p];
    if (!q.choices.empty()) return (int)q.choices.size();
    if (q.step > 0.0101 * (q.hi - q.lo) && q.hi > q.lo) return (int)std::lround((q.hi - q.lo) / q.step) + 1;
    return 0;
}

// The cursor's mark on a control at x, y, w, h (true: it's being edited).
inline bool focus(const View& v, float x, float y, float w, float h, int p) {
    const bool on = v.cursor == p, ed = on && v.editing;
    if (ed) v.fill(x, y, w, h, v.color("accent"));
    else if (on) v.fill(x, y, 4, h, v.color("accent"));
    return ed;
}

inline void box(const View& v, float x, float y, float w, float h, int p, const std::string& label = "", bool dim = false) {
    const ParamDef& q = v.def->params[(size_t)p];
    const int n = choices(v, p);
    // (an On/Off switch fills "good" when on; a two-way choice like Mono/Stereo doesn't)
    const std::string val = valueText(v, p);
    const bool sw = n == 2 && (val == "On" || val == "Off"), on = sw && val == "On";
    v.fill(x, y + 1, w, h - 2, v.color(on ? "good" : "inset"));
    const bool ed = focus(v, x, y + 1, w, h - 2, p);
    const uint32_t ink = ed ? v.color("on-accent") : on ? v.color("base") : v.color("text");
    const uint32_t dimInk = ed ? View::alpha(v.color("on-accent"), 0.7f) : on ? View::alpha(v.color("base"), 0.75f) : v.color("text-dim");
    v.text(x + 8, y + 1, w - 18, h / 2 - 1, label.empty() ? q.name : label, 16, MPCS_ALIGN_LEFT, dimInk);
    v.text(x + 8, y + h / 2, w - 18, h / 2 - 1, val, 18, MPCS_ALIGN_LEFT,       // (on the fill: its own ink, focused or not)
           ed || on ? ink : v.cursor == p ? v.color("accent") : dim ? v.color("text-dim") : ink);
    if (n == 0) {                                                       // the level bar
        const float bh = h - 8, f = pos(v, p) * bh;
        v.fill(x + w - 6, y + 4, 3, bh, View::alpha(v.color("line"), 0.8f));
        v.fill(x + w - 6, y + 4 + bh - f, 3, f, ed ? ink : v.color("accent"));
    }
}

// A field: the name over the value, small (a group's knob in stock's window).
inline void field(const View& v, float x, float y, float w, float h, int p, const std::string& label = "", bool dim = false) {
    const bool ed = focus(v, x, y + 2, w, h - 4, p);
    const std::string name = label.empty() ? v.def->params[(size_t)p].name : label;
    v.text(x + 8, y + 2, w - 10, h / 2 - 2, name, 16, MPCS_ALIGN_LEFT, ed ? View::alpha(v.color("on-accent"), 0.7f) : v.color("text-dim"));
    v.text(x + 8, y + h / 2, w - 10, h / 2 - 2, valueText(v, p), 18, MPCS_ALIGN_LEFT,
           ed ? v.color("on-accent") : v.cursor == p ? v.color("accent") : dim ? v.color("text-dim") : v.color("text"));
}

// An arc (degrees, 0 = right, clockwise on screen) as line segments.
inline void arc(const View& v, float cx, float cy, float r, float a0, float a1, float lw, uint32_t c) {
    std::vector<float> xy;
    const int n = std::max(2, (int)std::ceil(std::fabs(a1 - a0) / 12.0f));
    for (int i = 0; i <= n; ++i) {
        const float a = (a0 + (a1 - a0) * (float)i / (float)n) * 3.14159265f / 180.0f;
        xy.push_back(cx + r * std::cos(a)); xy.push_back(cy + r * std::sin(a));
    }
    v.poly(xy, lw, c);
}

// A faceplate knob: the dial (270 degrees, from bottom left) left in the
// cell, the name over the value to its right.
inline void dial(const View& v, float x, float y, float w, float h, int p, const std::string& label = "") {
    const bool ed = focus(v, x, y + 1, w, h - 2, p);
    const float r = std::min(12.0f, h / 2 - 3), cx = x + 10 + r, cy = y + h / 2;
    const float f = pos(v, p), a0 = 135, a1 = 135 + 270 * f;
    const uint32_t track = ed ? View::alpha(v.color("on-accent"), 0.35f) : v.color("line");
    const uint32_t lit = ed ? v.color("on-accent") : v.color("accent");
    arc(v, cx, cy, r, 135, 405, 3, track);
    if (f > 0.002f) arc(v, cx, cy, r, a0, a1, 3, lit);
    const float a = a1 * 3.14159265f / 180.0f;
    v.line(cx, cy, cx + (r - 2) * std::cos(a), cy + (r - 2) * std::sin(a), 2, ed ? v.color("on-accent") : v.color("text"));
    const float tx = cx + r + 8, tw = x + w - tx - 2;
    const std::string name = label.empty() ? v.def->params[(size_t)p].name : label;
    v.text(tx, y + 1, tw, h / 2 - 1, name, 16, MPCS_ALIGN_LEFT, ed ? View::alpha(v.color("on-accent"), 0.7f) : v.color("text-dim"));
    v.text(tx, y + h / 2, tw, h / 2 - 1, valueText(v, p), 18, MPCS_ALIGN_LEFT,
           ed ? v.color("on-accent") : v.cursor == p ? v.color("accent") : v.color("text"));
}

// A Classic faceplate: stock's knob columns (each top to bottom), two
// columns a section; more than two go on later sections.
inline void faceplate(const View& v, const std::vector<std::vector<int>>& cols, float top = View::kTitleH + 2, float rows = 4) {
    const size_t first = (size_t)std::max(0, v.section) * 2;
    const float rh = (View::H - top - 2) / rows, cw = (View::W - 8) / 2;
    for (size_t c = first; c < cols.size() && c < first + 2; ++c)
        for (size_t r = 0; r < cols[c].size() && r < (size_t)rows; ++r)
            dial(v, 4 + (float)(c - first) * cw, top + (float)r * rh, cw - 4, rh, cols[c][r]);
}

// An envelope's shape (our instruments' pages): attack up, decay to the
// sustain level (0..1), held, release down. Each stage as wide as the square
// root of its time over its longest (so short ones still show).
inline void envelope(const View& v, float x, float y, float w, float h, float a, float d, float s, float r,
                     float aMax, float dMax, float rMax) {
    v.fill(x, y, w, h, v.color("inset"));
    auto part = [](float t, float mx) { return std::sqrt(std::clamp(t / mx, 0.0f, 1.0f)); };
    const float top = y + 6, bot = y + h - 6, iw = w - 16;
    const float wa = iw * 0.28f * part(a, aMax), wd = iw * 0.28f * part(d, dMax), ws = iw * 0.2f, wr = iw * 0.24f * part(r, rMax);
    const float x0 = x + 8, sy = bot - (bot - top) * std::clamp(s, 0.0f, 1.0f);
    v.line(x + 4, bot, x + w - 4, bot, 1, v.color("line"));
    v.poly({ x0, bot, x0 + wa, top, x0 + wa + wd, sy, x0 + wa + wd + ws, sy, x0 + wa + wd + ws + wr, bot }, 2, v.color("accent"));
    v.stroke(x, y, w, h, 1, v.color("line"));
}

// A response curve over 20 Hz .. 20 kHz (log across), `db(hz)` -> dB,
// lo..hi dB up the side; a 0 dB line when it's in range.
inline void curve(const View& v, float x, float y, float w, float h, const std::function<float(float)>& db, float lo = -24, float hi = 24) {
    v.fill(x, y, w, h, v.color("inset"));
    for (float hz : { 100.0f, 1000.0f, 10000.0f }) {                // decades
        const float gx = x + w * std::log(hz / 20.0f) / std::log(1000.0f);
        v.line(gx, y, gx, y + h, 1, v.color("line"));
    }
    auto py = [&](float d) { return y + h * (hi - std::clamp(d, lo, hi)) / (hi - lo); };
    if (lo < 0 && hi > 0) v.line(x, py(0), x + w, py(0), 1, v.color("text-dim"));
    std::vector<float> xy;
    const int n = (int)w / 2;
    for (int i = 0; i <= n; ++i) {
        const float t = (float)i / (float)n, hz = 20.0f * std::pow(1000.0f, t);
        xy.push_back(x + w * t); xy.push_back(py(db(hz)));
    }
    v.poly(xy, 2, v.color("accent"));
    v.stroke(x, y, w, h, 1, v.color("line"));
}

} // namespace mpcs::fx::page
