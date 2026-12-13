#!/bin/bash
# Checks that .clap files load on the MPC Sample: it has glibc 2.39 and
# GCC 13's libstdc++, so a plugin may ask for no newer symbol versions.
#   tools/check_unit_libs.sh build/clap/*.clap
OBJDUMP=${OBJDUMP:-aarch64-linux-gnu-objdump}
bad=0
for f in "$@"; do
    if ! $OBJDUMP -f "$f" | grep -q "aarch64"; then echo "$f: not an aarch64 file"; bad=1; continue; fi
    new=$($OBJDUMP -T "$f" | grep -E '\(GLIBC_2\.(4[0-9]|[5-9][0-9])\)|\(GLIBCXX_3\.4\.(3[3-9]|[4-9][0-9])\)|\(CXXABI_1\.3\.(1[5-9]|[2-9][0-9])\)' || true)
    if [ -n "$new" ]; then echo "$f: needs libraries newer than the unit's:"; echo "$new"; bad=1
    elif ! $OBJDUMP -T "$f" | grep -q ' clap_entry$'; then echo "$f: no clap_entry exported"; bad=1
    else echo "$f: OK"; fi
done
exit $bad
