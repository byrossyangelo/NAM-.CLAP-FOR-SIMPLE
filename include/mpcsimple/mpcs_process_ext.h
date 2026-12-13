/* MPC Simple - our CLAP extension for SAMPLE PROCESSES (plain C, for any
 * plugin developer).
 *
 * A CLAP effect processes audio as it streams, a block at a time, always
 * the same length out as in. Sample Edit's PROCESS works on a whole sample
 * at once and may change its length, need it all before starting
 * (normalize), or make several samples (split to L / R). A plugin offering
 * this extension is such a process: MPC Simple lists it in PROCESS, shows
 * its CLAP params as the process's settings, and calls run() with the whole
 * sample and its START..END.
 *
 * A process plugin needs no audio ports and is never activated: the host
 * creates it, sets its params (clap_plugin_params.flush), calls run() and
 * destroys it. Mark it with the feature MPCS_PLUGIN_FEATURE_SAMPLE_PROCESS.
 * Put the .clap in the SD card's "MPC-Simple/Plugins" folder.
 *
 * Sample data is 32-bit float, interleaved, -1..1 nominal.
 */
#pragma once
#include <clap/clap.h>

#ifdef __cplusplus
extern "C" {
#endif

static CLAP_CONSTEXPR const char MPCS_EXT_SAMPLE_PROCESS[] = "com.mpcsimple.sample-process/1";
static CLAP_CONSTEXPR const char MPCS_PLUGIN_FEATURE_SAMPLE_PROCESS[] = "mpcsimple-sample-process";

enum {
   /* Works on the whole sample (START..END are ignored). Replacing the
    * sample resets its START / END when the length changes. */
   MPCS_PROCESS_WHOLE_SAMPLE = 1 << 0,
   /* The result is always a new sample (no RESULT choice). */
   MPCS_PROCESS_ALWAYS_NEW = 1 << 1,
   /* Replacing the sample resets START / END to the whole sample. */
   MPCS_PROCESS_RESET_TRIM = 1 << 2,
   /* Only START..END changes and the length stays: AUDITION plays START..END. */
   MPCS_PROCESS_SAME_LENGTH = 1 << 3,
   /* START..END is replaced by audio of a new length: AUDITION plays that. */
   MPCS_PROCESS_RANGE_RESIZES = 1 << 4,
   /* It makes several samples (emit() more than once): NAME is a base and
    * each result's suffix is added. Implies ALWAYS_NEW. */
   MPCS_PROCESS_SEVERAL = 1 << 5,
};

typedef struct mpcs_sample {
   uint32_t     sample_rate;
   uint32_t     channel_count;
   uint64_t     frame_count;
   const float *data;            /* frame_count * channel_count, interleaved */
} mpcs_sample_t;

typedef struct mpcs_process_context {
   double project_tempo;         /* BPM */
   double sample_tempo;          /* BPM detected for the sample; 0 = unknown */
} mpcs_process_context_t;

typedef struct mpcs_process_output {
   void *ctx;
   /* Hand over one result (copied). `name_suffix` ("" or " L") is added to
    * the NAME when there are several. Returns false if it was refused. */
   bool(CLAP_ABI *emit)(const struct mpcs_process_output *out,
                        const char                        *name_suffix,
                        uint32_t                           sample_rate,
                        uint32_t                           channel_count,
                        uint64_t                           frame_count,
                        const float                       *data);
   /* How far along (0..1). Returns false when the user cancelled: stop. */
   bool(CLAP_ABI *progress)(const struct mpcs_process_output *out, float done);
   /* Optional: where the results came from, so the sample's START / END /
    * LOOP and slices follow the audio (MPC Simple 1.0). Source frames
    * [src_start, src_end) became [dst_start, dst_end) of the result, evenly
    * stretched; `outside_kept` = the frames before and after are still
    * there (shifted along), else they were cut away. Without it the host
    * goes by the flags: SAME_LENGTH = nothing moved, RESET_TRIM = START..END
    * kept, WHOLE_SAMPLE = the whole sample stretched to the new length,
    * otherwise START..END replaced by what the new length leaves. */
   void(CLAP_ABI *moved)(const struct mpcs_process_output *out,
                         uint64_t src_start, uint64_t src_end,
                         uint64_t dst_start, uint64_t dst_end,
                         bool outside_kept);
} mpcs_process_output_t;

typedef struct mpcs_plugin_sample_process {
   /* MPCS_PROCESS_* flags for these param values (`count` id / value pairs:
    * a flag can depend on a setting, like "Split to 2"). [main-thread] */
   uint32_t(CLAP_ABI *flags)(const clap_plugin_t *plugin,
                             const clap_id       *param_ids,
                             const double        *values,
                             uint32_t             count);

   /* Is this param shown for these values? (A setting that only matters
    * for another setting's choice can hide.) May be NULL: all shown. [main-thread] */
   bool(CLAP_ABI *param_shown)(const clap_plugin_t *plugin,
                               clap_id              param_id,
                               const clap_id       *param_ids,
                               const double        *values,
                               uint32_t             count);

   /* A starting value for a param from the sample being edited (its rate,
    * its tempo). Return false to keep the default. May be NULL. [main-thread] */
   bool(CLAP_ABI *suggest)(const clap_plugin_t                *plugin,
                           clap_id                             param_id,
                           const mpcs_sample_t                *sample,
                           const mpcs_process_context_t       *context,
                           double                             *value);

   /* Process `in` (START..END = [start, end) frames; end <= frame_count) and
    * emit() the result(s). Return false when it can't run (nothing chosen,
    * a mono sample for a stereo-only process). Called off the main thread;
    * it may take as long as it needs, calling progress() now and then. */
   bool(CLAP_ABI *run)(const clap_plugin_t         *plugin,
                       const mpcs_sample_t         *in,
                       uint64_t                     start,
                       uint64_t                     end,
                       const mpcs_process_output_t *out);
} mpcs_plugin_sample_process_t;

#ifdef __cplusplus
}
#endif
