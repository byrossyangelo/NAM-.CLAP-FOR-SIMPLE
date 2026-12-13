# MPC Simple plugin SDK - builds the examples as .clap files for the unit.
#
#   cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-mpc.cmake -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
#   tools/check_unit_libs.sh build/clap/*.clap
#
# Your own plugin: a plain CLAP plugin needs only include/ and the CLAP
# headers (third_party/clap/include). An SDK plugin is one .cpp with
# MPCS_EFFECT(<name>); add it with mpcs_sdk_plugin(<name> <sources...>).
cmake_minimum_required(VERSION 3.17)
project(mpc_simple_plugin_sdk C CXX)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(MPCS_SDK_INCLUDES
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/mpcsimple"
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/clap/include")

# A .clap the unit loads: hidden symbols but clap_entry, and libstdc++ /
# libgcc linked in (the unit has GCC 13's; a newer compiler's would not load).
function(mpcs_clap_module target)
    set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".clap"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/clap"
        C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
        POSITION_INDEPENDENT_CODE ON)
    target_include_directories(${target} PRIVATE ${MPCS_SDK_INCLUDES})
    target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc -Wl,--no-undefined $<$<CONFIG:Release>:-s>)
    target_link_libraries(${target} PRIVATE m)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64")      # (the unit: glibc 2.39 symbol versions)
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/sdk/glibc_compat.c")
    endif()
endfunction()

# An SDK plugin: its sources, the SDK, and a registry listing MPCS_EFFECT(<name>).
function(mpcs_sdk_plugin name)
    set(_reg "${CMAKE_BINARY_DIR}/registry_${name}.cpp")
    file(WRITE "${_reg}"
        "// Generated - do not edit.\n#include \"mpcs_effect.h\"\n"
        "const mpcs::fx::EffectDef& mpcs_effect_${name}();\n"
        "namespace mpcs::fx {\nconst std::vector<const EffectDef*>& builtinEffects() {\n"
        "    static const std::vector<const EffectDef*> v = { &mpcs_effect_${name}() };\n    return v;\n}\n}\n")
    add_library(${name} MODULE ${ARGN} "${_reg}"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/mpcs_effect.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/clap_entry.cpp")
    mpcs_clap_module(${name})
endfunction()

# Like mpcs_sdk_plugin, but the plugin brings its own clap_entry (listed in ARGN),
# e.g. to keep the path CLAP passes to init().
function(mpcs_sdk_plugin_own_entry name)
    set(_reg "${CMAKE_BINARY_DIR}/registry_${name}.cpp")
    file(WRITE "${_reg}"
        "// Generated - do not edit.\n#include \"mpcs_effect.h\"\n"
        "const mpcs::fx::EffectDef& mpcs_effect_${name}();\n"
        "namespace mpcs::fx {\nconst std::vector<const EffectDef*>& builtinEffects() {\n"
        "    static const std::vector<const EffectDef*> v = { &mpcs_effect_${name}() };\n    return v;\n}\n}\n")
    add_library(${name} MODULE ${ARGN} "${_reg}"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/mpcs_effect.cpp")
    mpcs_clap_module(${name})
endfunction()

# A plain CLAP instrument with a page of its own (no SDK).
add_library(scope_synth MODULE examples/scope_synth/scope_synth.c)
mpcs_clap_module(scope_synth)

# SDK effects.
mpcs_sdk_plugin(utility examples/sdk_utility/utility.cpp)
mpcs_sdk_plugin(compressor examples/sdk_compressor/compressor.cpp)

# Neural Amp Modeler: runs .nam models from MPC-Simple/Plugins/nam_models/.
# -O3 and no errno / trap bookkeeping so the inner loops vectorise (NEON on the
# unit); not -ffast-math, the plugin relies on isfinite().
mpcs_sdk_plugin_own_entry(nam examples/nam/nam_plugin.cpp examples/nam/nam_entry.cpp)
target_compile_options(nam PRIVATE -O3 -fno-math-errno -fno-trapping-math)
target_include_directories(nam PRIVATE examples/nam)
set_target_properties(nam PROPERTIES OUTPUT_NAME "NeuralAmpModeler")
