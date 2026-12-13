/* MPC Simple - our own CLAP extension (plain C, for any plugin developer).
 *
 * A CLAP host only knows a parameter's range, so it turns knobs straight
 * across it. Plugins that want better handling on MPC Simple's knobs and
 * encoder can offer this extension from clap_plugin.get_extension(). It is
 * optional: plugins without it work, with even knob travel.
 *
 * Every function is [main-thread] and must not depend on the plugin being
 * active.
 */
#pragma once
#include <clap/clap.h>

#ifdef __cplusplus
extern "C" {
#endif

static CLAP_CONSTEXPR const char MPCS_EXT_PARAM_HINTS[] = "com.mpcsimple.param-hints/1";

enum {
   MPCS_CURVE_LINEAR = 0,  /* knob travel even across min..max */
   MPCS_CURVE_LOG = 1,     /* knob travel on a log curve (min must be > 0): Hz, ms, Q */
};

typedef struct mpcs_plugin_param_hints {
   /* How a knob travels across the parameter's range. */
   uint32_t(CLAP_ABI *curve)(const clap_plugin_t *plugin, clap_id param_id);

   /* One encoder detent, in the parameter's plain units (0.5 for a dB gain).
    * Return 0 for the host's default (stepped: 1; log: 1/200 of the travel;
    * otherwise 1/200 of the range). */
   double(CLAP_ABI *step)(const clap_plugin_t *plugin, clap_id param_id);

   /* A short text for slot lists ("Medium", "1/8"), from the given values
    * (`count` pairs of param id and plain value). Return false for none. */
   bool(CLAP_ABI *summary)(const clap_plugin_t *plugin,
                           const clap_id       *param_ids,
                           const double        *values,
                           uint32_t             count,
                           char                *out_buffer,
                           uint32_t             out_buffer_capacity);
} mpcs_plugin_param_hints_t;

/* A setting's wording that depends on the others (a delay's TIME reads as a
 * note value when SYNC is on, in ms when it's off). Optional; without it the
 * host uses clap_plugin_params.value_to_text. */
static CLAP_CONSTEXPR const char MPCS_EXT_PARAM_TEXT[] = "com.mpcsimple.param-text/1";

typedef struct mpcs_plugin_param_text {
   /* The text for `param_id` at `value` (plain units), given the slot's
    * settings (`count` pairs of param id and plain value). Return false to
    * fall back to value_to_text. */
   bool(CLAP_ABI *text)(const clap_plugin_t *plugin,
                        clap_id              param_id,
                        double               value,
                        const clap_id       *param_ids,
                        const double        *values,
                        uint32_t             count,
                        char                *out_buffer,
                        uint32_t             out_buffer_capacity);
} mpcs_plugin_param_text_t;

/* Sidechain buses, the way the MPC's Mother Ducker works: a SEND effect
 * passes its audio through unchanged and MPC Simple adds that audio to a
 * bus; a RECEIVE effect hears the bus on its second audio input port (the
 * sidechain, stereo, not main). A setting of the plugin picks the bus
 * (a stepped parameter, 1 = the first bus). An effect earlier in the mix
 * than the sends it listens to hears them one audio block late. */
static CLAP_CONSTEXPR const char MPCS_EXT_SIDECHAIN_BUS[] = "com.mpcsimple.sidechain-bus/1";

enum {
   MPCS_SIDECHAIN_SEND = 1,
   MPCS_SIDECHAIN_RECEIVE = 2,
};

typedef struct mpcs_plugin_sidechain_bus {
   /* MPCS_SIDECHAIN_SEND or MPCS_SIDECHAIN_RECEIVE. */
   uint32_t(CLAP_ABI *role)(const clap_plugin_t *plugin);
   /* The parameter that picks the bus. */
   clap_id(CLAP_ABI *bus_param)(const clap_plugin_t *plugin);
} mpcs_plugin_sidechain_bus_t;

/* MPC Simple's own built-in effects only (compiled into the app): the
 * effect's DSP object, so the app's screens can play it live - Flex Beat's
 * and Pad FX's pads. Not for plugins from the card. */
static CLAP_CONSTEXPR const char MPCS_EXT_BUILTIN_OBJECT[] = "com.mpcsimple.builtin-object/1";

typedef struct mpcs_plugin_builtin_object {
   /* The mpcs::fx::Dsp the plugin runs (null before it's activated). [main-thread] */
   void *(CLAP_ABI *object)(const clap_plugin_t *plugin);
} mpcs_plugin_builtin_object_t;

#ifdef __cplusplus
}
#endif
