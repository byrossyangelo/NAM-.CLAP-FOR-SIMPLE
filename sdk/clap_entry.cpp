// MPC Simple - the entry point of a standalone .clap built from our effects
// (not part of the app, which reaches them through builtinFactory()).
#include "mpcs_effect.h"
#include <cstring>

static bool entryInit(const char*) { return true; }
static void entryDeinit() {}
static const void* entryFactory(const char* id) {
    if (std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0) return mpcs::fx::builtinFactory();
    if (std::strcmp(id, CLAP_PRESET_DISCOVERY_FACTORY_ID) == 0 || std::strcmp(id, CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT) == 0)
        return mpcs::fx::builtinPresetFactory();            // (factory presets, if any)
    return nullptr;
}

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = { CLAP_VERSION, entryInit, entryDeinit, entryFactory };
