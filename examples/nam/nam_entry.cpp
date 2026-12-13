// CLAP entry point for the NAM plugin: like sdk/clap_entry.cpp, but it keeps
// the path MPC Simple passes to init() so the plugin can find the nam_models
// folder beside the .clap.
#include "mpcs_effect.h"
#include <cstring>
#include <string>

std::string g_namPluginPath;

static bool entryInit(const char* path) { g_namPluginPath = path ? path : ""; return true; }
static void entryDeinit() {}
static const void* entryFactory(const char* id) {
    if (std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0) return mpcs::fx::builtinFactory();
    if (std::strcmp(id, CLAP_PRESET_DISCOVERY_FACTORY_ID) == 0 || std::strcmp(id, CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT) == 0)
        return mpcs::fx::builtinPresetFactory();
    return nullptr;
}

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = { CLAP_VERSION, entryInit, entryDeinit, entryFactory };
