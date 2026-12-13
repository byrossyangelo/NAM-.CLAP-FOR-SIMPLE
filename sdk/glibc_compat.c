/*
 * MPC Simple plugin SDK - glibc symbol-version pins (linked into every
 * .clap built for the unit by CMakeLists.txt).
 *
 * A newer build machine's glibc (2.43) gives sqrtf, atan2f and log10f new
 * symbol versions; the MPC Sample has glibc 2.39, so a plugin asking for
 * GLIBC_2.43 fails to load. These wrappers call the same functions at their
 * aarch64 baseline version (GLIBC_2.17), which the unit has. Add a function
 * here the same way if tools/check_unit_libs.sh names another one.
 */

#if !defined(__aarch64__)
# error "glibc_compat.c is only for the aarch64 cross build"
#endif

/* The real, baseline-version implementations live in libm as sqrtf@GLIBC_2.17
 * and atan2f@GLIBC_2.17. We rename pinned-version references here as
 * _mpcs_old_sqrtf / _mpcs_old_atan2f so our thin wrappers below can call them
 * without recursing into themselves. */
__asm__(".symver _mpcs_old_sqrtf,  sqrtf@GLIBC_2.17");
__asm__(".symver _mpcs_old_atan2f, atan2f@GLIBC_2.17");
__asm__(".symver _mpcs_old_log10f, log10f@GLIBC_2.17");
extern float _mpcs_old_sqrtf (float x);
extern float _mpcs_old_atan2f(float y, float x);
extern float _mpcs_old_log10f(float x);

/* Our own sqrtf/atan2f definitions. The linker picks these over libm's
 * because they are already defined in a regular object file; libm's are only
 * considered for still-undefined references.
 *
 * CRUCIAL: these wrappers MUST have HIDDEN visibility. Our binary links with
 * -rdynamic or exports more than clap_entry, which
 * exports every non-static symbol to the dynamic symbol table. If our
 * unversioned sqrtf is in dynsym, the dynamic linker's search for
 * sqrtf@GLIBC_2.17 FINDS OUR WRAPPER FIRST (unversioned symbols satisfy any
 * version query), fills the PLT/GOT entry with our wrapper's own address, and
 * our wrapper's `return _mpcs_old_sqrtf(x)` call recurses infinitely into
 * itself. (Seen on the unit: a 50+ frame "sqrtf -> sqrtf -> sqrtf"
 * backtrace.) Hidden visibility keeps the wrapper out of dynsym; the dynamic
 * linker then resolves sqrtf@GLIBC_2.17 straight through to libm as intended. */
__attribute__((visibility("hidden"))) float sqrtf (float x)         { return _mpcs_old_sqrtf (x);    }
__attribute__((visibility("hidden"))) float atan2f(float y, float x){ return _mpcs_old_atan2f(y, x); }
__attribute__((visibility("hidden"))) float log10f(float x)          { return _mpcs_old_log10f(x);    }
