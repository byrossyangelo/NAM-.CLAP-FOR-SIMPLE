/* Scope Synth - a minimal plain-C CLAP instrument for MPC Simple.
 *
 * It shows what a plugin needs for a page of its own on the unit, without
 * the C++ SDK: only <clap/clap.h> and <mpcsimple/mpcs_screen_ext.h>.
 *
 *   - a saw voice (the last key held plays), LEVEL and DECAY settings
 *   - the page: a scrolling waveform of what it plays, a record that turns
 *     while a note sounds, and the two settings with MPC Simple's cursor
 *
 * The audio thread writes what the page shows (the waveform columns, the
 * record's angle) into atomics; draw() reads them on the main thread and
 * asks for the next frame, so the page animates while it shows (MPC Simple
 * draws at most 30 frames a second, only while the page is up).
 *
 * MIT License (see LICENSE). */
#include <clap/clap.h>
#include <mpcsimple/mpcs_screen_ext.h>

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI_F 3.14159265f

/* ---- settings ---------------------------------------------------------- */
enum { P_LEVEL, P_DECAY, P_COUNT };

typedef struct {
   const char *name;
   double min, max, def;
} param_def;

static const param_def k_params[P_COUNT] = {
   { "Level", 0.0, 1.0, 0.8 },   /* 0..1, shown as % */
   { "Decay", 0.05, 4.0, 1.0 },  /* seconds to -60 dB */
};

/* ---- what the page shows (audio thread writes, main thread reads) ------ */
#define COLS 512          /* waveform columns kept (a power of two) */
#define COL_FRAMES 128    /* frames a column: about 3 s across the page at 44.1 kHz */

typedef struct {
   clap_plugin_t plugin;                /* first: the pointer the host gets */
   const clap_host_t *host;
   const mpcs_host_screen_t *screen;    /* MPC Simple's screen-host extension */

   /* settings: the audio thread applies events; the main thread reads */
   _Atomic double value[P_COUNT];

   /* the voice (audio thread only) */
   float sr, phase, inc, env, coef;
   int key;                            /* -1: none held */
   float col_lo, col_hi;
   int col_n;

   /* shown on the page */
   _Atomic float lo[COLS], hi[COLS];
   _Atomic uint32_t cols;              /* columns written so far */
   _Atomic float angle;                /* the record, radians */
   _Atomic int shown_key;              /* -1: silent */
} scope_t;

static scope_t *self(const clap_plugin_t *p) { return (scope_t *)p->plugin_data; }

static double get(scope_t *s, int i) { return atomic_load_explicit(&s->value[i], memory_order_relaxed); }

/* ---- the voice --------------------------------------------------------- */
static void note_on(scope_t *s, int key, double vel) {
   s->key = key;
   s->inc = 440.0f * powf(2.0f, (key - 69) / 12.0f) / s->sr;
   s->env = (float)vel;
   s->coef = powf(0.001f, 1.0f / ((float)get(s, P_DECAY) * s->sr));
   atomic_store_explicit(&s->shown_key, key, memory_order_relaxed);
}

static void note_off(scope_t *s, int key) {
   if (key != -1 && key != s->key) return;
   s->key = -1;
   s->coef = powf(0.001f, 1.0f / (0.05f * s->sr)); /* a short release */
}

static void apply_event(scope_t *s, const clap_event_header_t *h) {
   if (h->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
   switch (h->type) {
   case CLAP_EVENT_NOTE_ON: {
      const clap_event_note_t *e = (const clap_event_note_t *)h;
      if (e->velocity <= 0) note_off(s, e->key);
      else note_on(s, e->key, e->velocity);
      break;
   }
   case CLAP_EVENT_NOTE_OFF:
   case CLAP_EVENT_NOTE_CHOKE: note_off(s, ((const clap_event_note_t *)h)->key); break;
   case CLAP_EVENT_MIDI: {                      /* (a host sending MIDI 1.0 instead) */
      const clap_event_midi_t *e = (const clap_event_midi_t *)h;
      const uint8_t st = e->data[0] & 0xF0;
      if (st == 0x90 && e->data[2] > 0) note_on(s, e->data[1], e->data[2] / 127.0);
      else if (st == 0x80 || st == 0x90) note_off(s, e->data[1]);
      break;
   }
   case CLAP_EVENT_PARAM_VALUE: {
      const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
      if (e->param_id < P_COUNT) {
         const param_def *d = &k_params[e->param_id];
         const double v = e->value < d->min ? d->min : e->value > d->max ? d->max : e->value;
         atomic_store_explicit(&s->value[e->param_id], v, memory_order_relaxed);
      }
      break;
   }
   default: break;
   }
}

static void render(scope_t *s, float *L, float *R, uint32_t from, uint32_t to) {
   const float level = (float)get(s, P_LEVEL);
   float turned = 0;
   for (uint32_t i = from; i < to; ++i) {
      float out = 0;
      if (s->env > 0.0001f) {
         out = (2.0f * s->phase - 1.0f) * s->env * level * 0.5f;
         s->phase += s->inc;
         if (s->phase >= 1.0f) s->phase -= 1.0f;
         s->env *= s->coef;
         turned += s->env;                        /* the record slows as the note fades */
      } else if (s->env != 0) {
         s->env = 0;
         atomic_store_explicit(&s->shown_key, -1, memory_order_relaxed);
      }
      L[i] = R[i] = out;
      /* one waveform column per COL_FRAMES frames: its lowest and highest */
      if (out < s->col_lo) s->col_lo = out;
      if (out > s->col_hi) s->col_hi = out;
      if (++s->col_n == COL_FRAMES) {
         const uint32_t c = atomic_load_explicit(&s->cols, memory_order_relaxed);
         atomic_store_explicit(&s->lo[c & (COLS - 1)], s->col_lo, memory_order_relaxed);
         atomic_store_explicit(&s->hi[c & (COLS - 1)], s->col_hi, memory_order_relaxed);
         atomic_store_explicit(&s->cols, c + 1, memory_order_release);
         s->col_lo = s->col_hi = 0;
         s->col_n = 0;
      }
   }
   /* 33 1/3 RPM while the note is at full level */
   const float a = atomic_load_explicit(&s->angle, memory_order_relaxed)
                 + turned * (2.0f * PI_F * 33.333f / 60.0f) / s->sr;
   atomic_store_explicit(&s->angle, fmodf(a, 2.0f * PI_F), memory_order_relaxed);
}

static clap_process_status process(const clap_plugin_t *p, const clap_process_t *pr) {
   scope_t *s = self(p);
   if (pr->audio_outputs_count < 1 || pr->audio_outputs[0].channel_count < 2) return CLAP_PROCESS_ERROR;
   float *L = pr->audio_outputs[0].data32[0], *R = pr->audio_outputs[0].data32[1];
   const uint32_t n = pr->frames_count, nev = pr->in_events->size(pr->in_events);
   uint32_t done = 0;
   for (uint32_t k = 0; k < nev; ++k) {              /* each event at its frame */
      const clap_event_header_t *h = pr->in_events->get(pr->in_events, k);
      const uint32_t at = h->time < n ? h->time : n;
      if (at > done) { render(s, L, R, done, at); done = at; }
      apply_event(s, h);
   }
   render(s, L, R, done, n);
   return CLAP_PROCESS_CONTINUE;
}

/* ---- the page (main thread) -------------------------------------------- */
static bool screen_open(const clap_plugin_t *p, uint32_t w, uint32_t h) {
   (void)p;
   return w >= 320 && h >= 160;
}
static void screen_close(const clap_plugin_t *p) { (void)p; }

static void note_name(int key, char *out, size_t cap) {
   static const char *names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
   if (key < 0) snprintf(out, cap, "-");
   else snprintf(out, cap, "%s%d", names[key % 12], key / 12 - 2);   /* MPC naming: 60 = C3 */
}

static void value_text(int id, double v, char *out, size_t cap) {
   if (id == P_LEVEL) snprintf(out, cap, "%d%%", (int)lround(v * 100.0));
   else snprintf(out, cap, "%.2f s", v);
}

static void screen_draw(const clap_plugin_t *p, mpcs_canvas_t *c, const mpcs_host_screen_t *h,
                        const mpcs_screen_focus_t *focus) {
   scope_t *s = self(p);
   const uint32_t base = h->color(c, "base"), inset = h->color(c, "inset"), line = h->color(c, "line"),
                  text = h->color(c, "text"), dim = h->color(c, "text-dim"), accent = h->color(c, "accent"),
                  on_accent = h->color(c, "on-accent"), wave = h->color(c, "wave");
   h->fill_rect(c, 0, 0, 320, 160, base);

   /* title and the note playing */
   char nn[16];
   note_name(atomic_load_explicit(&s->shown_key, memory_order_relaxed), nn, sizeof nn);
   h->text(c, 8, 2, 200, 22, "Scope Synth", 18, MPCS_ALIGN_LEFT, text);
   h->text(c, 160, 2, 56, 22, nn, 18, MPCS_ALIGN_RIGHT, accent);

   /* the waveform, newest at the right */
   const float wx = 8, wy = 28, ww = 208, wh = 124, mid = wy + wh / 2;
   h->fill_rect(c, wx, wy, ww, wh, inset);
   h->line(c, wx, mid, wx + ww, mid, 1, line);
   const uint32_t cols = atomic_load_explicit(&s->cols, memory_order_acquire);
   for (uint32_t i = 0; i < (uint32_t)ww; ++i) {
      const uint32_t back = (uint32_t)ww - i;            /* columns before the newest */
      if (back > cols) continue;
      const uint32_t k = (cols - back) & (COLS - 1);
      const float lo = atomic_load_explicit(&s->lo[k], memory_order_relaxed);
      const float hi = atomic_load_explicit(&s->hi[k], memory_order_relaxed);
      if (hi - lo < 0.002f) continue;
      h->line(c, wx + i + 0.5f, mid - hi * wh, wx + i + 0.5f, mid - lo * wh + 1, 1, wave);
   }

   /* the record: a ring and a label line turning with the note */
   const float cx = 270, cy = 74, r = 40;
   float ring[2 * 33];
   for (int i = 0; i <= 32; ++i) {
      ring[2 * i] = cx + r * cosf(2.0f * PI_F * i / 32);
      ring[2 * i + 1] = cy + r * sinf(2.0f * PI_F * i / 32);
   }
   h->polyline(c, ring, 33, 2, dim);
   const float a = atomic_load_explicit(&s->angle, memory_order_relaxed);
   h->line(c, cx, cy, cx + (r - 4) * cosf(a), cy + (r - 4) * sinf(a), 3, accent);
   h->fill_rect(c, cx - 4, cy - 4, 8, 8, text);

   /* the settings, the cursor's highlighted (MPC Simple does the editing) */
   for (int i = 0; i < P_COUNT; ++i) {
      char v[24], row[40];
      value_text(i, h->value(c, (clap_id)i), v, sizeof v);
      snprintf(row, sizeof row, "%s %s", k_params[i].name, v);
      const float y = 120 + i * 20;
      const bool cur = focus && focus->cursor == (clap_id)i;
      if (cur) h->fill_rect(c, 222, y, 96, 20, accent);
      if (cur && focus->editing) h->stroke_rect(c, 222, y, 96, 20, 2, text);
      h->text(c, 226, y, 90, 20, row, 16, MPCS_ALIGN_LEFT, cur ? on_accent : text);
   }

   /* the next frame: the page animates while it shows */
   h->request_redraw(s->host);
}

static const mpcs_plugin_screen_t k_screen = { screen_open, screen_close, screen_draw, NULL };

/* ---- ports ------------------------------------------------------------- */
static uint32_t audio_count(const clap_plugin_t *p, bool is_input) { (void)p; return is_input ? 0 : 1; }
static bool audio_get(const clap_plugin_t *p, uint32_t i, bool is_input, clap_audio_port_info_t *info) {
   (void)p;
   if (is_input || i != 0) return false;
   memset(info, 0, sizeof *info);
   info->id = 0;
   snprintf(info->name, sizeof info->name, "Output");
   info->flags = CLAP_AUDIO_PORT_IS_MAIN;
   info->channel_count = 2;
   info->port_type = CLAP_PORT_STEREO;
   info->in_place_pair = CLAP_INVALID_ID;
   return true;
}
static const clap_plugin_audio_ports_t k_audio_ports = { audio_count, audio_get };

static uint32_t note_count(const clap_plugin_t *p, bool is_input) { (void)p; return is_input ? 1 : 0; }
static bool note_get(const clap_plugin_t *p, uint32_t i, bool is_input, clap_note_port_info_t *info) {
   (void)p;
   if (!is_input || i != 0) return false;
   memset(info, 0, sizeof *info);
   info->id = 0;
   info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
   info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
   snprintf(info->name, sizeof info->name, "Notes");
   return true;
}
static const clap_plugin_note_ports_t k_note_ports = { note_count, note_get };

/* ---- settings (clap.params) --------------------------------------------- */
static uint32_t params_count(const clap_plugin_t *p) { (void)p; return P_COUNT; }
static bool params_info(const clap_plugin_t *p, uint32_t i, clap_param_info_t *info) {
   (void)p;
   if (i >= P_COUNT) return false;
   memset(info, 0, sizeof *info);
   info->id = i;
   info->flags = CLAP_PARAM_IS_AUTOMATABLE;
   snprintf(info->name, sizeof info->name, "%s", k_params[i].name);
   info->min_value = k_params[i].min;
   info->max_value = k_params[i].max;
   info->default_value = k_params[i].def;
   return true;
}
static bool params_value(const clap_plugin_t *p, clap_id id, double *v) {
   if (id >= P_COUNT) return false;
   *v = get(self(p), (int)id);
   return true;
}
static bool params_to_text(const clap_plugin_t *p, clap_id id, double v, char *out, uint32_t cap) {
   (void)p;
   if (id >= P_COUNT) return false;
   value_text((int)id, v, out, cap);
   return true;
}
static bool params_from_text(const clap_plugin_t *p, clap_id id, const char *t, double *v) {
   (void)p;
   if (id >= P_COUNT) return false;
   *v = atof(t) / (id == P_LEVEL ? 100.0 : 1.0);
   return true;
}
static void params_flush(const clap_plugin_t *p, const clap_input_events_t *in, const clap_output_events_t *out) {
   (void)out;
   const uint32_t n = in->size(in);
   for (uint32_t k = 0; k < n; ++k) {
      const clap_event_header_t *h = in->get(in, k);
      if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE) apply_event(self(p), h);
   }
}
static const clap_plugin_params_t k_params_ext = { params_count, params_info, params_value,
                                                    params_to_text, params_from_text, params_flush };

/* ---- state (clap.state): the two settings ------------------------------- */
static bool state_save(const clap_plugin_t *p, const clap_ostream_t *os) {
   double v[P_COUNT];
   for (int i = 0; i < P_COUNT; ++i) v[i] = get(self(p), i);
   return os->write(os, v, sizeof v) == (int64_t)sizeof v;
}
static bool state_load(const clap_plugin_t *p, const clap_istream_t *is) {
   double v[P_COUNT];
   if (is->read(is, v, sizeof v) != (int64_t)sizeof v) return false;
   for (int i = 0; i < P_COUNT; ++i) {
      const double x = v[i] < k_params[i].min ? k_params[i].min : v[i] > k_params[i].max ? k_params[i].max : v[i];
      atomic_store_explicit(&self(p)->value[i], x, memory_order_relaxed);
   }
   return true;
}
static const clap_plugin_state_t k_state = { state_save, state_load };

/* ---- the plugin --------------------------------------------------------- */
static bool plugin_init(const clap_plugin_t *p) {
   scope_t *s = self(p);
   /* MPC Simple offers its screen-host extension; another host gives NULL (no page) */
   s->screen = (const mpcs_host_screen_t *)s->host->get_extension(s->host, MPCS_EXT_SCREEN_HOST);
   return true;
}
static void plugin_destroy(const clap_plugin_t *p) { free(self(p)); }
static bool plugin_activate(const clap_plugin_t *p, double sr, uint32_t min_frames, uint32_t max_frames) {
   (void)min_frames; (void)max_frames;
   scope_t *s = self(p);
   s->sr = (float)sr;
   s->env = 0; s->key = -1; s->phase = 0; s->col_n = 0; s->col_lo = s->col_hi = 0;
   return true;
}
static void plugin_deactivate(const clap_plugin_t *p) { (void)p; }
static bool plugin_start(const clap_plugin_t *p) { (void)p; return true; }
static void plugin_stop(const clap_plugin_t *p) { (void)p; }
static void plugin_reset(const clap_plugin_t *p) { scope_t *s = self(p); s->env = 0; s->key = -1; }
static const void *plugin_ext(const clap_plugin_t *p, const char *id) {
   if (!strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &k_audio_ports;
   if (!strcmp(id, CLAP_EXT_NOTE_PORTS)) return &k_note_ports;
   if (!strcmp(id, CLAP_EXT_PARAMS)) return &k_params_ext;
   if (!strcmp(id, CLAP_EXT_STATE)) return &k_state;
   if (!strcmp(id, MPCS_EXT_SCREEN)) return self(p)->screen ? &k_screen : NULL;
   return NULL;
}
static void plugin_main(const clap_plugin_t *p) { (void)p; }

static const char *const k_features[] = { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, NULL };
static const clap_plugin_descriptor_t k_desc = {
   CLAP_VERSION_INIT, "com.mpcsimple.example.scope-synth", "Scope Synth", "MPC Simple SDK example",
   "", "", "", "1.0.0", "A saw voice with a page of its own: a scrolling waveform and a turning record.",
   k_features,
};

static const clap_plugin_t *create(const clap_host_t *host) {
   scope_t *s = (scope_t *)calloc(1, sizeof *s);
   if (!s) return NULL;
   const clap_plugin_t p = { &k_desc, s, plugin_init, plugin_destroy, plugin_activate, plugin_deactivate,
                             plugin_start, plugin_stop, plugin_reset, process, plugin_ext, plugin_main };
   s->plugin = p;
   s->host = host;
   s->sr = 44100; s->key = -1;
   for (int i = 0; i < P_COUNT; ++i) atomic_init(&s->value[i], k_params[i].def);
   atomic_init(&s->shown_key, -1);
   return &s->plugin;
}

/* ---- the factory and the entry ------------------------------------------ */
static uint32_t factory_count(const clap_plugin_factory_t *f) { (void)f; return 1; }
static const clap_plugin_descriptor_t *factory_desc(const clap_plugin_factory_t *f, uint32_t i) {
   (void)f;
   return i == 0 ? &k_desc : NULL;
}
static const clap_plugin_t *factory_create(const clap_plugin_factory_t *f, const clap_host_t *host, const char *id) {
   (void)f;
   return strcmp(id, k_desc.id) == 0 ? create(host) : NULL;
}
static const clap_plugin_factory_t k_factory = { factory_count, factory_desc, factory_create };

static bool entry_init(const char *path) { (void)path; return true; }
static void entry_deinit(void) {}
static const void *entry_factory(const char *id) { return strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &k_factory : NULL; }

CLAP_EXPORT const clap_plugin_entry_t clap_entry = { CLAP_VERSION_INIT, entry_init, entry_deinit, entry_factory };
