// MPC Simple - the CLAP plugin behind every MPCS_EFFECT (see mpcs_effect.h).
#include "mpcs_effect.h"
#include "mpcs_fx_ext.h"
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <sstream>

namespace mpcs::fx {
namespace {

struct Inst {
    clap_plugin_t plug{};
    const EffectDef* def = nullptr;
    const clap_host_t* host = nullptr;
    std::vector<float> p;                   // settings, in units
    // What the Dsp has: `p` glided to (review 2026-11-04: a jump once a
    // block zippered and clicked on gain, MIX and filter moves).
    std::vector<float> cur;
    std::unique_ptr<Dsp> dsp;
    Ctx ctx;
    bool dirty = true;
    bool jump = true;                       // the next block takes `p` as it is (activate, a state load)
    bool gliding = false;
    Pads pads;                              // a page that plays the pads: MPC Simple's side
};
constexpr uint32_t kGlideBlock = 32;        // frames between glide steps
constexpr float kGlideMs = 10.0f;           // the glide's time constant

Inst* self(const clap_plugin_t* pl) { return static_cast<Inst*>(pl->plugin_data); }

void setValue(Inst& s, clap_id id, double v) {
    if (id >= s.p.size()) return;
    s.p[id] = clampTo(s.def->params[id], (float)v);
    s.dirty = true;
}
void applyEvents(Inst& s, const clap_input_events_t* in) {
    if (!in) return;
    const uint32_t n = in->size(in);
    for (uint32_t i = 0; i < n; ++i) {
        const clap_event_header_t* h = in->get(in, i);
        if (!h || h->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;
        if (s.def->pads && s.dsp) {                  // (a page that plays the pads: its notes, at the block's start)
            if (h->type == CLAP_EVENT_NOTE_ON) { const auto* e = reinterpret_cast<const clap_event_note_t*>(h); if (e->key >= 0) s.dsp->noteOn(e->key, (float)e->velocity); continue; }
            if (h->type == CLAP_EVENT_NOTE_OFF || h->type == CLAP_EVENT_NOTE_CHOKE) { const auto* e = reinterpret_cast<const clap_event_note_t*>(h); if (e->key >= 0) s.dsp->noteOff(e->key); else s.dsp->allNotesOff(); continue; }
            if (h->type == CLAP_EVENT_NOTE_EXPRESSION) {
                const auto* e = reinterpret_cast<const clap_event_note_expression_t*>(h);
                if (e->expression_id == CLAP_NOTE_EXPRESSION_PRESSURE && e->key >= 0) s.dsp->notePressure(e->key, (float)e->value);
                continue;
            }
        }
        if (h->type != CLAP_EVENT_PARAM_VALUE) continue;
        const auto* e = reinterpret_cast<const clap_event_param_value_t*>(h);
        setValue(s, e->param_id, e->value);
    }
}

// ---- plugin ----
bool init(const clap_plugin_t* pl) {
    Inst& s = *self(pl);
    s.dsp = s.def->make();
    s.p.clear();
    for (const ParamDef& q : s.def->params) s.p.push_back(q.def);
    s.cur = s.p;
    if (s.def->pads && s.host && s.host->get_extension) {
        s.pads.h = s.host;
        s.pads.p = static_cast<const mpcs_host_pads_t*>(s.host->get_extension(s.host, MPCS_EXT_PADS_HOST));
    }
    return (bool)s.dsp;
}
void destroy(const clap_plugin_t* pl) { delete self(pl); }
bool activate(const clap_plugin_t* pl, double sr, uint32_t, uint32_t) {
    Inst& s = *self(pl);
    s.ctx.sr = (float)sr;
    s.dsp->prepare((float)sr);
    s.dirty = s.jump = true;
    return true;
}
void deactivate(const clap_plugin_t*) {}
bool startProcessing(const clap_plugin_t*) { return true; }
void stopProcessing(const clap_plugin_t*) {}
void reset(const clap_plugin_t* pl) { Inst& s = *self(pl); s.dsp->prepare(s.ctx.sr); s.dirty = s.jump = true; }

// A note or param event at its place in the block.
void applyOne(Inst& s, const clap_event_header_t* h) {
    if (h->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
    // A note starts with the settings sent before it (QA 2026-11-12: the host's
    // events are all at time 0, so a new instance's first notes ran on unset values).
    // Drums' p[] is never read before this set() (activate leaves `dirty`).
    auto settle = [&] { if (s.dirty) { s.dsp->set(s.p.data(), s.ctx); s.dirty = false; } };
    switch (h->type) {
        case CLAP_EVENT_PARAM_VALUE: {
            const auto* e = reinterpret_cast<const clap_event_param_value_t*>(h);
            setValue(s, e->param_id, e->value); break;
        }
        case CLAP_EVENT_NOTE_ON: {
            const auto* e = reinterpret_cast<const clap_event_note_t*>(h);
            if (e->key >= 0) { settle(); s.dsp->noteOn(e->key, (float)e->velocity); } break;
        }
        case CLAP_EVENT_NOTE_OFF: case CLAP_EVENT_NOTE_CHOKE: {
            const auto* e = reinterpret_cast<const clap_event_note_t*>(h);
            if (e->key >= 0) s.dsp->noteOff(e->key); else s.dsp->allNotesOff(); break;
        }
        case CLAP_EVENT_NOTE_EXPRESSION: {
            const auto* e = reinterpret_cast<const clap_event_note_expression_t*>(h);
            if (e->expression_id == CLAP_NOTE_EXPRESSION_PRESSURE && e->key >= 0) s.dsp->notePressure(e->key, (float)e->value);
            break;
        }
        case CLAP_EVENT_MIDI: {
            const auto* e = reinterpret_cast<const clap_event_midi_t*>(h);
            const int st = e->data[0] & 0xF0;
            if (st == 0x90 && e->data[2]) { settle(); s.dsp->noteOn(e->data[1], e->data[2] / 127.0f); }
            else if (st == 0x80 || st == 0x90) s.dsp->noteOff(e->data[1]);
            else if (st == 0xB0 && (e->data[1] == 120 || e->data[1] == 123)) s.dsp->allNotesOff();
            break;
        }
        default: break;
    }
}

// An instrument: silence, then the sound, split at each event so notes start
// where they fall in the block.
// The song position from the host's transport (none: stopped, where it was).
void songPosition(Ctx& c, const clap_event_transport_t* t) {
    if (!t || !(t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE)) { c.playing = false; return; }
    c.playing = (t->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
    c.beat = (double)t->song_pos_beats / (double)CLAP_BEATTIME_FACTOR;
    if ((t->flags & CLAP_TRANSPORT_HAS_TIME_SIGNATURE) && t->tsig_num > 0 && t->tsig_denom > 0)
        c.barBeats = 4.0 * t->tsig_num / t->tsig_denom;
}

clap_process_status processInstrument(Inst& s, const clap_process_t* pr) {
    if (pr->audio_outputs_count < 1 || pr->audio_outputs[0].channel_count < 1) return CLAP_PROCESS_CONTINUE;
    const uint32_t n = pr->frames_count;
    float** out = pr->audio_outputs[0].data32;
    float* L = out[0];
    float* R = pr->audio_outputs[0].channel_count > 1 ? out[1] : nullptr;
    std::fill(L, L + n, 0.0f);
    if (R) std::fill(R, R + n, 0.0f);
    float tmp[1024];
    auto render = [&](uint32_t from, uint32_t to) {
        if (s.dirty) { s.dsp->set(s.p.data(), s.ctx); s.dirty = false; }
        for (uint32_t off = from; off < to;) {
            const uint32_t k = std::min<uint32_t>(1024, to - off);
            Ctx c = s.ctx; c.beat = s.ctx.beatAt((int)off);
            if (R) s.dsp->process(L + off, R + off, (int)k, c);
            else { std::fill(tmp, tmp + k, 0.0f); s.dsp->process(L + off, tmp, (int)k, c); }
            off += k;
        }
    };
    const uint32_t ne = pr->in_events ? pr->in_events->size(pr->in_events) : 0;
    uint32_t at = 0;
    for (uint32_t i = 0; i < ne; ++i) {
        const clap_event_header_t* h = pr->in_events->get(pr->in_events, i);
        if (!h) continue;
        const uint32_t t = std::min(h->time, n);
        if (t > at) { render(at, t); at = t; }
        applyOne(s, h);
    }
    if (at < n) render(at, n);
    return CLAP_PROCESS_CONTINUE;
}

clap_process_status process(const clap_plugin_t* pl, const clap_process_t* pr) {
    Inst& s = *self(pl);
    if (pr->transport && (pr->transport->flags & CLAP_TRANSPORT_HAS_TEMPO) && std::fabs(pr->transport->tempo - s.ctx.bpm) > 0.01) {   // (a clock's jitter doesn't re-set every effect)
        s.ctx.bpm = pr->transport->tempo; s.dirty = true;
    }
    songPosition(s.ctx, pr->transport);
    if (s.def->instrument) return processInstrument(s, pr);
    applyEvents(s, pr->in_events);
    if (s.dirty) {                                   // what jumps jumps; what glides starts gliding
        s.dirty = false; s.gliding = false;
        for (size_t i = 0; i < s.p.size(); ++i) {
            if (s.jump || !smooths(s.def->params[i])) s.cur[i] = s.p[i];
            else s.gliding = s.gliding || s.cur[i] != s.p[i];
        }
        s.jump = false;
        if (!s.gliding) s.dsp->set(s.cur.data(), s.ctx);
    }
    if (pr->audio_outputs_count < 1 || pr->audio_outputs[0].channel_count < 1) return CLAP_PROCESS_CONTINUE;
    const uint32_t n = pr->frames_count;
    float** out = pr->audio_outputs[0].data32;
    float* L = out[0];
    float* R = pr->audio_outputs[0].channel_count > 1 ? out[1] : out[0];
    if (pr->audio_inputs_count > 0 && pr->audio_inputs[0].channel_count > 0) {
        float** in = pr->audio_inputs[0].data32;
        const float* iL = in[0];
        const float* iR = pr->audio_inputs[0].channel_count > 1 ? in[1] : in[0];
        if (iL != L) std::memcpy(L, iL, n * sizeof(float));
        if (R != L && iR != R) std::memcpy(R, iR, n * sizeof(float));
    }
    // A receiver's sidechain: the second input port (none = silence).
    const float* scL = nullptr; const float* scR = nullptr;
    if (s.def->sidechain == MPCS_SIDECHAIN_RECEIVE && pr->audio_inputs_count > 1 && pr->audio_inputs[1].channel_count > 0) {
        scL = pr->audio_inputs[1].data32[0];
        scR = pr->audio_inputs[1].channel_count > 1 ? pr->audio_inputs[1].data32[1] : scL;
    }
    const double beat0 = s.ctx.beat;
    auto run = [&](uint32_t from, uint32_t to) {
        if (R == L) {   // mono output: run the stereo DSP on a copy, keep the left
            float tmp[1024];
            for (uint32_t off = from; off < to; off += 1024) {
                const uint32_t k = std::min<uint32_t>(1024, to - off);
                std::memcpy(tmp, L + off, k * sizeof(float));
                s.ctx.scL = scL ? scL + off : nullptr; s.ctx.scR = scR ? scR + off : nullptr;
                s.ctx.beat = beat0; s.ctx.beat = s.ctx.beatAt((int)off);
                s.dsp->process(L + off, tmp, (int)k, s.ctx);
            }
        } else {
            s.ctx.scL = scL ? scL + from : nullptr; s.ctx.scR = scR ? scR + from : nullptr;
            s.ctx.beat = beat0; s.ctx.beat = s.ctx.beatAt((int)from);
            s.dsp->process(L + from, R + from, (int)(to - from), s.ctx);
        }
    };
    if (!s.gliding) run(0, n);
    else {                                           // gliding: a step every kGlideBlock frames
        // (QA round 13: a step's pull is for the frames it covers - a step per
        // call was a full 32 frames' pull, so a host's 1-frame blocks glided
        // 32 times faster, a jump again.)
        const float tau = s.ctx.sr * kGlideMs * 0.001f, aFull = 1.0f - std::exp(-(float)kGlideBlock / tau);
        for (uint32_t off = 0; off < n; off += kGlideBlock) {
            const uint32_t k = std::min(kGlideBlock, n - off);
            const float a = k == kGlideBlock ? aFull : 1.0f - std::exp(-(float)k / tau);
            bool moving = false;
            for (size_t i = 0; i < s.p.size(); ++i) {
                if (s.cur[i] == s.p[i]) continue;
                const ParamDef& q = s.def->params[i];
                s.cur[i] += (s.p[i] - s.cur[i]) * a;
                if (std::fabs(s.p[i] - s.cur[i]) <= 1e-5f * std::max(1e-6f, q.hi - q.lo)) s.cur[i] = s.p[i];   // (there: snapped)
                else moving = true;
            }
            s.dsp->set(s.cur.data(), s.ctx);
            run(off, std::min(n, off + kGlideBlock));
            s.gliding = moving;
            if (!moving && off + kGlideBlock < n) { run(off + kGlideBlock, n); break; }
        }
    }
    s.ctx.scL = s.ctx.scR = nullptr; s.ctx.beat = beat0;
    return CLAP_PROCESS_CONTINUE;
}

// ---- params ----
uint32_t paramCount(const clap_plugin_t* pl) { return (uint32_t)self(pl)->def->params.size(); }
bool paramInfo(const clap_plugin_t* pl, uint32_t i, clap_param_info_t* out) {
    const EffectDef& d = *self(pl)->def;
    if (i >= d.params.size()) return false;
    const ParamDef& q = d.params[i];
    std::memset(out, 0, sizeof *out);
    out->id = i;
    out->flags = CLAP_PARAM_IS_AUTOMATABLE;
    if (stepped(q)) out->flags |= CLAP_PARAM_IS_STEPPED;
    if (q.unit == Unit::Choice) out->flags |= CLAP_PARAM_IS_ENUM;
    std::snprintf(out->name, sizeof out->name, "%s", q.name.c_str());
    std::snprintf(out->module, sizeof out->module, "%s", q.module.c_str());
    out->min_value = q.lo; out->max_value = q.hi; out->default_value = q.def;
    return true;
}
bool paramValue(const clap_plugin_t* pl, clap_id id, double* v) {
    const Inst& s = *self(pl);
    if (id >= s.p.size()) return false;
    *v = s.p[id];
    return true;
}
bool valueToText(const clap_plugin_t* pl, clap_id id, double v, char* out, uint32_t cap) {
    const EffectDef& d = *self(pl)->def;
    if (id >= d.params.size() || cap == 0) return false;
    std::snprintf(out, cap, "%s", text(d.params[id], (float)v).c_str());
    return true;
}
bool textToValue(const clap_plugin_t* pl, clap_id id, const char* t, double* v) {
    const EffectDef& d = *self(pl)->def;
    if (id >= d.params.size()) return false;
    const ParamDef& q = d.params[id];
    for (size_t k = 0; k < q.choices.size(); ++k) if (q.choices[k] == t) { *v = (double)k; return true; }
    char* end = nullptr;
    const double x = std::strtod(t, &end);
    if (end == t) return false;
    *v = clampTo(q, (float)x);
    return true;
}
void paramFlush(const clap_plugin_t* pl, const clap_input_events_t* in, const clap_output_events_t*) { applyEvents(*self(pl), in); }
const clap_plugin_params_t kParams{ paramCount, paramInfo, paramValue, valueToText, textToValue, paramFlush };

// ---- state: "MPCS1" then one "id value" line per setting ----
bool stateSave(const clap_plugin_t* pl, const clap_ostream_t* os) {
    const Inst& s = *self(pl);
    std::ostringstream o;
    o.precision(9);
    o << "MPCS1\n";
    for (size_t i = 0; i < s.p.size(); ++i) o << i << ' ' << s.p[i] << '\n';
    const std::string b = o.str();
    size_t done = 0;
    while (done < b.size()) {
        const int64_t w = os->write(os, b.data() + done, b.size() - done);
        if (w <= 0) return false;
        done += (size_t)w;
    }
    return true;
}
bool stateLoad(const clap_plugin_t* pl, const clap_istream_t* is) {
    Inst& s = *self(pl);
    std::string b; char buf[512];
    for (;;) {
        const int64_t r = is->read(is, buf, sizeof buf);
        if (r < 0) return false;
        if (r == 0) break;
        b.append(buf, (size_t)r);
    }
    std::istringstream in(b);
    std::string magic; in >> magic;
    if (magic != "MPCS1") return false;
    unsigned id; double v;
    while (in >> id >> v) setValue(s, id, v);
    s.jump = true;                                   // (a loaded sound starts as it was saved, no glide)
    return true;
}
const clap_plugin_state_t kState{ stateSave, stateLoad };

// ---- audio ports: one stereo in (effects only), one stereo out; a
// sidechain receiver has a second stereo in, the sidechain ----
uint32_t portCount(const clap_plugin_t* pl, bool isIn) {
    const EffectDef& d = *self(pl)->def;
    if (!isIn) return 1;
    return d.instrument ? 0 : d.sidechain == MPCS_SIDECHAIN_RECEIVE ? 2 : 1;
}
bool portGet(const clap_plugin_t* pl, uint32_t i, bool isIn, clap_audio_port_info_t* out) {
    if (i >= portCount(pl, isIn)) return false;
    std::memset(out, 0, sizeof *out);
    out->id = i;
    std::snprintf(out->name, sizeof out->name, "%s", !isIn ? "Out" : i == 0 ? "In" : "Sidechain");
    out->flags = i == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0;
    out->channel_count = 2;
    out->port_type = CLAP_PORT_STEREO;
    out->in_place_pair = i == 0 ? 0 : CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t kPorts{ portCount, portGet };

// ---- note ports (instruments): one input, CLAP notes or MIDI ----
uint32_t notePortCount(const clap_plugin_t*, bool isIn) { return isIn ? 1 : 0; }
bool notePortGet(const clap_plugin_t*, uint32_t i, bool isIn, clap_note_port_info_t* out) {
    if (i != 0 || !isIn) return false;
    std::memset(out, 0, sizeof *out);
    out->id = 0;
    out->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    out->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    std::snprintf(out->name, sizeof out->name, "Notes");
    return true;
}
const clap_plugin_note_ports_t kNotePorts{ notePortCount, notePortGet };

// ---- remote-controls pages (only when the effect lists pages) ----
uint32_t pageCount(const clap_plugin_t* pl) { return (uint32_t)self(pl)->def->pages.size(); }
bool pageGet(const clap_plugin_t* pl, uint32_t i, clap_remote_controls_page_t* out) {
    const EffectDef& d = *self(pl)->def;
    if (i >= d.pages.size()) return false;
    std::memset(out, 0, sizeof *out);
    out->page_id = i;
    std::snprintf(out->page_name, sizeof out->page_name, "%s", d.pages[i].name.c_str());
    for (int k = 0; k < CLAP_REMOTE_CONTROLS_COUNT; ++k)
        out->param_ids[k] = k < (int)d.pages[i].params.size() ? (clap_id)d.pages[i].params[(size_t)k] : CLAP_INVALID_ID;
    return true;
}
const clap_plugin_remote_controls_t kPages{ pageCount, pageGet };

// ---- our param hints ----
uint32_t hintCurve(const clap_plugin_t* pl, clap_id id) {
    const EffectDef& d = *self(pl)->def;
    return id < d.params.size() && d.params[id].log ? MPCS_CURVE_LOG : MPCS_CURVE_LINEAR;
}
double hintStep(const clap_plugin_t* pl, clap_id id) {
    const EffectDef& d = *self(pl)->def;
    return id < d.params.size() ? detent(d.params[id]) : 0.0;
}
bool hintSummary(const clap_plugin_t* pl, const clap_id* ids, const double* vals, uint32_t n, char* out, uint32_t cap) {
    const EffectDef& d = *self(pl)->def;
    if (!d.summary || cap == 0) return false;
    std::vector<float> p;
    for (const ParamDef& q : d.params) p.push_back(q.def);
    for (uint32_t i = 0; i < n; ++i) if (ids[i] < p.size()) p[ids[i]] = clampTo(d.params[ids[i]], (float)vals[i]);
    const std::string t = d.summary(p.data());
    if (t.empty()) return false;
    std::snprintf(out, cap, "%s", t.c_str());
    return true;
}
const mpcs_plugin_param_hints_t kHints{ hintCurve, hintStep, hintSummary };

// ---- our param text (only for effects with textWith) ----
bool paramTextWith(const clap_plugin_t* pl, clap_id id, double v, const clap_id* ids, const double* vals, uint32_t n, char* out, uint32_t cap) {
    const EffectDef& d = *self(pl)->def;
    if (!d.textWith || id >= d.params.size() || cap == 0) return false;
    std::vector<float> p;
    for (const ParamDef& q : d.params) p.push_back(q.def);
    for (uint32_t i = 0; i < n; ++i) if (ids[i] < p.size()) p[ids[i]] = clampTo(d.params[ids[i]], (float)vals[i]);
    p[id] = clampTo(d.params[id], (float)v);
    const std::string t = d.textWith((int)id, p.data());
    if (t.empty()) return false;
    std::snprintf(out, cap, "%s", t.c_str());
    return true;
}
const mpcs_plugin_param_text_t kParamText{ paramTextWith };

// ---- our sidechain buses (only for sidechain effects) ----
uint32_t scRole(const clap_plugin_t* pl) { return self(pl)->def->sidechain; }
clap_id scBusParam(const clap_plugin_t* pl) { const int b = self(pl)->def->busParam; return b < 0 ? CLAP_INVALID_ID : (clap_id)b; }
const mpcs_plugin_sidechain_bus_t kSidechain{ scRole, scBusParam };

// ---- our screen extension (only for effects whose DSP has a page) ----
bool scrOpen(const clap_plugin_t* pl, uint32_t, uint32_t) { return self(pl)->dsp && self(pl)->dsp->hasView(); }
void scrClose(const clap_plugin_t*) {}
void scrDraw(const clap_plugin_t* pl, mpcs_canvas_t* c, const mpcs_host_screen_t* host, const mpcs_screen_focus_t* f) {
    Inst& s = *self(pl);
    View v{ c, host, s.def };
    if (s.def->pads) v.pads = &s.pads;
    if (f) { v.section = (int)f->section; v.cursor = f->cursor == CLAP_INVALID_ID ? -1 : (int)f->cursor; v.editing = f->editing; }
    s.dsp->draw(v);
}
uint32_t scrCursor(const clap_plugin_t* pl, clap_id* ids, uint32_t cap) {
    const auto& c = self(pl)->def->cursor;
    uint32_t n = 0;
    for (int p : c) if (n < cap) ids[n++] = (clap_id)p;
    return n;
}
const mpcs_plugin_screen_t kScreen{ scrOpen, scrClose, scrDraw, scrCursor };

// ---- our pads extension (only for effects with EffectDef::pads) ----
bool padsWanted(const clap_plugin_t* pl) { return self(pl)->def->pads && self(pl)->dsp; }
void padsPad(const clap_plugin_t* pl, uint32_t pad, uint32_t what, double v) { Inst& s = *self(pl); if (s.dsp) s.dsp->pad(s.pads, (int)pad, (int)what, (float)v); }
uint32_t padsKeyInfo(const clap_plugin_t* pl, uint32_t key, char* label, uint32_t cap) {
    Inst& s = *self(pl);
    std::string l;
    const uint32_t a = s.dsp ? s.dsp->keyInfo((int)key, l) : 0;
    if (label && cap) std::snprintf(label, cap, "%s", l.c_str());
    return a;
}
void padsKey(const clap_plugin_t* pl, uint32_t key, uint32_t action) { Inst& s = *self(pl); if (s.dsp) s.dsp->key(s.pads, (int)key, (int)action); }
const mpcs_plugin_pads_t kPadsExt{ padsWanted, padsPad, padsKeyInfo, padsKey };

// ---- tail: the DSP's, in frames ----
uint32_t tailGet(const clap_plugin_t* pl) {
    const Inst& s = *self(pl);
    const double t = s.dsp ? s.dsp->tail() : 0.0;
    if (!std::isfinite(t)) return UINT32_MAX;
    return (uint32_t)std::clamp(t * s.ctx.sr, 0.0, (double)(UINT32_MAX - 1));
}
const clap_plugin_tail_t kTail{ tailGet };

// ---- preset-load: a factory preset (load key = its index), every other
// setting back to its default ----
bool presetFromLocation(const clap_plugin_t* pl, uint32_t kind, const char*, const char* key) {
    Inst& s = *self(pl);
    const auto& ps = s.def->presets;
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN || !key) return false;
    char* end = nullptr;
    const long i = std::strtol(key, &end, 10);
    if (end == key || i < 0 || i >= (long)ps.size()) return false;
    for (size_t k = 0; k < s.p.size(); ++k) s.p[k] = s.def->params[k].def;
    for (const auto& [id, v] : ps[(size_t)i].values) if (id >= 0 && id < (int)s.p.size()) s.p[(size_t)id] = clampTo(s.def->params[(size_t)id], v);
    s.dirty = s.jump = true;
    if (const auto* hp = static_cast<const clap_host_preset_load_t*>(s.host && s.host->get_extension ? s.host->get_extension(s.host, CLAP_EXT_PRESET_LOAD) : nullptr))
        if (hp->loaded) hp->loaded(s.host, kind, nullptr, key);
    return true;
}
const clap_plugin_preset_load_t kPresetLoad{ presetFromLocation };

const mpcs_plugin_builtin_object_t kBuiltinObject{ [](const clap_plugin_t* pl) -> void* { return self(pl)->dsp.get(); } };

const void* getExtension(const clap_plugin_t* pl, const char* id) {
    if (!std::strcmp(id, MPCS_EXT_BUILTIN_OBJECT)) return &kBuiltinObject;
    if (!std::strcmp(id, CLAP_EXT_PRESET_LOAD) && !self(pl)->def->presets.empty()) return &kPresetLoad;
    if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &kParams;
    if (!std::strcmp(id, CLAP_EXT_TAIL) && !self(pl)->def->instrument) return &kTail;
    if (!std::strcmp(id, CLAP_EXT_STATE)) return &kState;
    if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &kPorts;
    if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS) && (self(pl)->def->instrument || self(pl)->def->pads)) return &kNotePorts;
    if (!std::strcmp(id, MPCS_EXT_PARAM_HINTS)) return &kHints;
    if (!std::strcmp(id, MPCS_EXT_PARAM_TEXT) && self(pl)->def->textWith) return &kParamText;
    if (!std::strcmp(id, MPCS_EXT_SIDECHAIN_BUS) && self(pl)->def->sidechain == MPCS_SIDECHAIN_SEND) return &kSidechain;   // (a receiver is just its second input)
    if (!std::strcmp(id, CLAP_EXT_REMOTE_CONTROLS) && !self(pl)->def->pages.empty()) return &kPages;
    if (!std::strcmp(id, MPCS_EXT_SCREEN) && self(pl)->dsp && self(pl)->dsp->hasView()) return &kScreen;
    if (!std::strcmp(id, MPCS_EXT_PADS) && self(pl)->def->pads) return &kPadsExt;
    return nullptr;
}
void onMainThread(const clap_plugin_t*) {}

// ---- the built-in factory ----
struct Entry { const EffectDef* def; clap_plugin_descriptor_t desc; const char* features[3]; };
std::deque<Entry>& entries() {
    static std::deque<Entry> e = [] {
        std::deque<Entry> v;
        for (const EffectDef* d : builtinEffects()) {
            v.push_back({});
            Entry& x = v.back();
            x.def = d;
            x.features[0] = d->instrument ? CLAP_PLUGIN_FEATURE_INSTRUMENT : CLAP_PLUGIN_FEATURE_AUDIO_EFFECT;
            x.features[1] = d->feature.empty() ? nullptr : d->feature.c_str();
            x.features[2] = nullptr;
            x.desc = { CLAP_VERSION, d->id.c_str(), d->name.c_str(), "MPC Simple", "", "", "", d->version.c_str(), "", x.features };
        }
        return v;
    }();
    return e;
}
uint32_t facCount(const clap_plugin_factory_t*) { return (uint32_t)entries().size(); }
const clap_plugin_descriptor_t* facDesc(const clap_plugin_factory_t*, uint32_t i) {
    return i < entries().size() ? &entries()[i].desc : nullptr;
}
const clap_plugin_t* facCreate(const clap_plugin_factory_t*, const clap_host_t* host, const char* id) {
    if (!clap_version_is_compatible(host->clap_version)) return nullptr;
    for (const Entry& e : entries())
        if (e.def->id == id) return createPlugin(*e.def, &e.desc, host);
    return nullptr;
}
const clap_plugin_factory_t kFactory{ facCount, facDesc, facCreate };

// ---- preset discovery: a provider per effect with factory presets ----
struct PresetProvider {
    const EffectDef* def = nullptr;
    std::string id, name;
    clap_preset_discovery_provider_descriptor_t desc{};
};
std::deque<PresetProvider>& presetProviders() {
    static std::deque<PresetProvider> v = [] {
        std::deque<PresetProvider> out;
        for (const EffectDef* d : builtinEffects()) {
            if (d->presets.empty()) continue;
            out.push_back({});
            PresetProvider& p = out.back();
            p.def = d; p.id = d->id + ".presets"; p.name = d->name + " presets";
            p.desc = { CLAP_VERSION, p.id.c_str(), p.name.c_str(), "MPC Simple" };
        }
        return out;
    }();
    return v;
}
struct ProviderInst { clap_preset_discovery_provider_t prov{}; const PresetProvider* src = nullptr; const clap_preset_discovery_indexer_t* indexer = nullptr; };
bool provInit(const clap_preset_discovery_provider_t* pv) {
    const auto* s = static_cast<const ProviderInst*>(pv->provider_data);
    const clap_preset_discovery_location_t loc{ CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT, "Factory", CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr };
    return s->indexer->declare_location(s->indexer, &loc);
}
void provDestroy(const clap_preset_discovery_provider_t* pv) { delete static_cast<ProviderInst*>(pv->provider_data); }
bool provMetadata(const clap_preset_discovery_provider_t* pv, uint32_t kind, const char*, const clap_preset_discovery_metadata_receiver_t* r) {
    const auto* s = static_cast<const ProviderInst*>(pv->provider_data);
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN) return false;
    const auto& ps = s->src->def->presets;
    for (size_t i = 0; i < ps.size(); ++i) {
        const std::string key = std::to_string(i);
        if (!r->begin_preset(r, ps[i].name.c_str(), key.c_str())) break;
        const clap_universal_plugin_id_t pid{ "clap", s->src->def->id.c_str() };
        r->add_plugin_id(r, &pid);
        r->set_flags(r, CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT);
        r->add_creator(r, "MPC Simple");
        if (!ps[i].feature.empty()) r->add_feature(r, ps[i].feature.c_str());
    }
    return true;
}
const void* provExtension(const clap_preset_discovery_provider_t*, const char*) { return nullptr; }
uint32_t pdCount(const clap_preset_discovery_factory_t*) { return (uint32_t)presetProviders().size(); }
const clap_preset_discovery_provider_descriptor_t* pdDesc(const clap_preset_discovery_factory_t*, uint32_t i) {
    return i < presetProviders().size() ? &presetProviders()[i].desc : nullptr;
}
const clap_preset_discovery_provider_t* pdCreate(const clap_preset_discovery_factory_t*, const clap_preset_discovery_indexer_t* ix, const char* id) {
    for (const PresetProvider& p : presetProviders())
        if (p.id == id) {
            auto* s = new ProviderInst;
            s->src = &p; s->indexer = ix;
            s->prov = { &p.desc, s, provInit, provDestroy, provMetadata, provExtension };
            return &s->prov;
        }
    return nullptr;
}
const clap_preset_discovery_factory_t kPresetFactory{ pdCount, pdDesc, pdCreate };

} // namespace

const clap_preset_discovery_factory_t* builtinPresetFactory() { return &kPresetFactory; }

const clap_plugin_t* createPlugin(const EffectDef& def, const clap_plugin_descriptor_t* desc, const clap_host_t* host) {
    Inst* s = new Inst;
    s->def = &def; s->host = host;
    s->plug.desc = desc;
    s->plug.plugin_data = s;
    s->plug.init = init; s->plug.destroy = destroy;
    s->plug.activate = activate; s->plug.deactivate = deactivate;
    s->plug.start_processing = startProcessing; s->plug.stop_processing = stopProcessing;
    s->plug.reset = reset; s->plug.process = process;
    s->plug.get_extension = getExtension; s->plug.on_main_thread = onMainThread;
    return &s->plug;
}

const clap_plugin_factory_t* builtinFactory() { return &kFactory; }

} // namespace mpcs::fx
