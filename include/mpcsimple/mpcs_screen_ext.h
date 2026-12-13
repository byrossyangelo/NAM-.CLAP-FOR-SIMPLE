/* MPC Simple - plugin screens (plain C, for any plugin developer).
 * See README.md, "A Page of Its Own".
 *
 * MPC Simple has no window system (it draws straight to a 320x240 display,
 * no touch), so it doesn't offer CLAP's clap.gui. A plugin that offers this
 * extension instead gets a page of its own in the effect window (and the
 * plugin program screen): 320 x 160 pixels between the soft keys and the
 * knob band. F2 switches between the page (VIEW) and MPC Simple's list of
 * its settings (SETTINGS).
 *
 * MPC Simple keeps the controls: -/+ step the sections (the plugin's
 * remote-controls pages), Q1-Q3 / SHIFT Q4-Q6 are the section's settings,
 * turning moves a cursor over the settings and a push edits the one under
 * it. draw() is told what to highlight. Pads always play pads.
 *
 * Every function is [main-thread]. A draw must take under 3 ms: a page that
 * runs over three times in a row is switched off until the next start.
 * The settings to draw come from the host (value()): they're what the knobs
 * show, even before the audio has them. Live values (meters) are the
 * plugin's own business: write them from the audio thread with atomics,
 * read them in draw(). A page of a slot that isn't playing is drawn by an
 * idle instance: its meters rest.
 */
#pragma once
#include <clap/clap.h>

#ifdef __cplusplus
extern "C" {
#endif

static CLAP_CONSTEXPR const char MPCS_EXT_SCREEN[] = "com.mpcsimple.screen/1";
static CLAP_CONSTEXPR const char MPCS_EXT_SCREEN_HOST[] = "com.mpcsimple.screen-host/1";

/* The host's drawing surface, valid only inside draw(). */
typedef struct mpcs_canvas mpcs_canvas_t;
/* MPC Simple's screen-host extension (below), declared here for draw(). */
struct mpcs_host_screen;

/* What to highlight: MPC Simple does the editing. */
typedef struct mpcs_screen_focus {
   uint32_t section;   /* the remote-controls page that's current (the knobs) */
   clap_id  cursor;    /* the setting under the cursor; CLAP_INVALID_ID: none */
   bool     editing;   /* the cursor's setting is being edited */
} mpcs_screen_focus_t;

enum {
   MPCS_ALIGN_LEFT = 0,
   MPCS_ALIGN_CENTER = 1,
   MPCS_ALIGN_RIGHT = 2,
};

/* Offered by the plugin from clap_plugin.get_extension(MPCS_EXT_SCREEN). */
typedef struct mpcs_plugin_screen {
   /* The page is about to show at width x height (320 x 160). False: no page now. */
   bool(CLAP_ABI *open)(const clap_plugin_t *plugin, uint32_t width, uint32_t height);
   void(CLAP_ABI *close)(const clap_plugin_t *plugin);
   /* Draw the whole page. `host` is MPC Simple's screen-host extension. */
   void(CLAP_ABI *draw)(const clap_plugin_t *plugin, mpcs_canvas_t *canvas,
                        const struct mpcs_host_screen *host, const mpcs_screen_focus_t *focus);
   /* Optional (may be null): the order the cursor walks the settings in.
    * Returns how many ids it wrote; 0 = the sections' order. */
   uint32_t(CLAP_ABI *cursor_order)(const clap_plugin_t *plugin, clap_id *ids, uint32_t capacity);
} mpcs_plugin_screen_t;

/* Offered by MPC Simple from clap_host.get_extension(MPCS_EXT_SCREEN_HOST).
 * Coordinates are page pixels (0,0 = the page's top left). Colors are
 * 0xAARRGGBB; take them from color() so the page follows the THEME. */
typedef struct mpcs_host_screen {
   /* Draw again soon (at most 30 times a second, only while the page shows). */
   void(CLAP_ABI *request_redraw)(const clap_host_t *host);
   /* A theme color: "base", "surface", "inset", "line", "text", "text-dim",
    * "accent", "on-accent" (text on an accent fill), "good", "warn", "wave".
    * Unknown names give "text". */
   uint32_t(CLAP_ABI *color)(const mpcs_canvas_t *canvas, const char *name);
   /* A setting's value as the slot has it now (CLAP param units). */
   double(CLAP_ABI *value)(const mpcs_canvas_t *canvas, clap_id param_id);
   void(CLAP_ABI *fill_rect)(mpcs_canvas_t *canvas, float x, float y, float w, float h, uint32_t argb);
   void(CLAP_ABI *stroke_rect)(mpcs_canvas_t *canvas, float x, float y, float w, float h, float width, uint32_t argb);
   void(CLAP_ABI *line)(mpcs_canvas_t *canvas, float x0, float y0, float x1, float y1, float width, uint32_t argb);
   void(CLAP_ABI *polyline)(mpcs_canvas_t *canvas, const float *xy, uint32_t points, float width, uint32_t argb);
   /* Text in MPC Simple's font, fitted into the box: size_px 16, 18, 22 or 28
    * (others round to the nearest; nothing smaller than 16). */
   void(CLAP_ABI *text)(mpcs_canvas_t *canvas, float x, float y, float w, float h, const char *utf8,
                        uint32_t size_px, uint32_t align, uint32_t argb);
   /* MPC Simple's level meter (0.4 s peak hold, then gravity): linear level
    * and held peak, as Sample Record shows them. */
   void(CLAP_ABI *meter)(mpcs_canvas_t *canvas, float x, float y, float w, float h,
                         float level, float hold, bool vertical);
   /* Pixels, w x h, 0xAARRGGBB, `stride` pixels a row. */
   void(CLAP_ABI *image)(mpcs_canvas_t *canvas, float x, float y, uint32_t w, uint32_t h,
                         const uint32_t *argb, uint32_t stride);
} mpcs_host_screen_t;

#ifdef __cplusplus
}
#endif
