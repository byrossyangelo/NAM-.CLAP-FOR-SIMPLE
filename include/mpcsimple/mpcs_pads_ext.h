/* MPC Simple - a plugin page that plays the pads (plain C, for any plugin developer).
 *
 * A plugin with a page of its own (mpcs_screen_ext.h) can take the pads
 * while that page shows: they then play the plugin instead of the program.
 * It can also light the pads and use two soft keys of its own.
 *
 * The sound: each pad comes to the plugin's note input port (offer
 * clap.note-ports with one input, CLAP dialect) as CLAP note events, in
 * every copy of the plugin that runs (a program's insert runs once for each
 * track that plays the program):
 *   CLAP_EVENT_NOTE_ON          key = the pad, 0..127 (bank A pad 1 = 0,
 *                               bank B pad 1 = 16 ...), velocity 0..1
 *   CLAP_EVENT_NOTE_EXPRESSION  CLAP_NOTE_EXPRESSION_PRESSURE, the pad's
 *                               pressure 0..1 while it's held
 *   CLAP_EVENT_NOTE_OFF         let go
 *
 * The page: pad() tells the plugin on the main thread too (to pick what the
 * knobs show, light the pads, redraw).
 *
 * The keys: SHIFT + F1 and SHIFT + F3 (F1 is BACK, F2 VIEW / SETTINGS, F3
 * BYPASS, SHIFT + F2 PRESETS). Each can take a click, a double click (two
 * within 0.4 s) and a long press (held 0.5 s). A key that takes no double
 * click acts at once; one that does waits 0.4 s to tell a click from a
 * double click.
 *
 * Every function here is [main-thread].
 */
#pragma once
#include <clap/clap.h>

#ifdef __cplusplus
extern "C" {
#endif

static CLAP_CONSTEXPR const char MPCS_EXT_PADS[] = "com.mpcsimple.pads/1";
static CLAP_CONSTEXPR const char MPCS_EXT_PADS_HOST[] = "com.mpcsimple.pads-host/1";

/* pad(): what happened */
enum {
   MPCS_PAD_DOWN = 0,       /* value = velocity 0..1 */
   MPCS_PAD_PRESSURE = 1,   /* value = pressure 0..1 */
   MPCS_PAD_UP = 2,         /* value = 0 */
};

/* The soft keys */
enum {
   MPCS_KEY_SHIFT_F1 = 0,
   MPCS_KEY_SHIFT_F3 = 1,
};

/* key_info(): the actions a key takes (bits); key(): the one that happened */
enum {
   MPCS_KEY_CLICK = 1,
   MPCS_KEY_DOUBLE = 2,
   MPCS_KEY_LONG = 4,
};

/* set_light(): the pad shows what the host would light it with. */
static CLAP_CONSTEXPR const uint32_t MPCS_PAD_LIGHT_HOST = 0x00000001u;

/* Offered by the plugin from clap_plugin.get_extension(MPCS_EXT_PADS). */
typedef struct mpcs_plugin_pads {
   /* True: while its page shows, the pads play the plugin. Asked when the
    * page opens and each time it's drawn. */
   bool(CLAP_ABI *wants_pads)(const clap_plugin_t *plugin);
   /* A pad while the page shows (pad 0..127, what MPCS_PAD_*). The sound
    * side gets the same as note events (above). May be null. */
   void(CLAP_ABI *pad)(const clap_plugin_t *plugin, uint32_t pad, uint32_t what, double value);
   /* Key `key` (MPCS_KEY_SHIFT_F1 / _F3): its label (shown while SHIFT is
    * held, in capitals; "" none) and the actions it takes (MPCS_KEY_* bits,
    * 0 = the key isn't used). Asked each time the soft keys are drawn. */
   uint32_t(CLAP_ABI *key_info)(const clap_plugin_t *plugin, uint32_t key, char *label, uint32_t capacity);
   /* Key `key` was used: `action` is one MPCS_KEY_* bit. */
   void(CLAP_ABI *key)(const clap_plugin_t *plugin, uint32_t key, uint32_t action);
} mpcs_plugin_pads_t;

/* Offered by MPC Simple from clap_host.get_extension(MPCS_EXT_PADS_HOST).
 * Only the plugin whose page shows is heard; the rest are ignored. */
typedef struct mpcs_host_pads {
   /* Light pad `pad` (0..127; the bank shown lights) 0xAARRGGBB: alpha is
    * ignored, 0 = off, MPCS_PAD_LIGHT_HOST = as the host would. Every pad is
    * MPCS_PAD_LIGHT_HOST when the page opens; the plugin's lights go when it
    * closes. */
   void(CLAP_ABI *set_light)(const clap_host_t *host, uint32_t pad, uint32_t argb);
   /* A setting as the slot has it now (CLAP param units). */
   double(CLAP_ABI *value)(const clap_host_t *host, clap_id param_id);
   /* Change a setting as the user would: saved with the project, UNDO takes
    * it back, every running copy gets it. */
   void(CLAP_ABI *set_value)(const clap_host_t *host, clap_id param_id, double value);
   /* Make `section` (a remote-controls page) the one the knobs show. */
   void(CLAP_ABI *show_section)(const clap_host_t *host, uint32_t section);
} mpcs_host_pads_t;

#ifdef __cplusplus
}
#endif
