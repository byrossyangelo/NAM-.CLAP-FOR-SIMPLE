#!/usr/bin/env python3
"""compare.py DIR TEST_NAM_BINARY : runs every model in DIR through the C++ engine and compares with the numpy reference."""
import json, subprocess, sys, numpy as np
d, exe = sys.argv[1], sys.argv[2]
man = json.load(open(f"{d}/manifest.json")); ok = True
for name in man:
    for seed in (7, 99):
        subprocess.run([exe, "run", f"{d}/{name}.nam", f"{d}/input.f32", f"{d}/{name}.out.f32", str(seed)], check=True)
        out = np.fromfile(f"{d}/{name}.out.f32", np.float32); ref = np.fromfile(f"{d}/{name}.ref.f32", np.float32)
        err = np.max(np.abs(out - ref)); scale = max(np.max(np.abs(ref)), 1e-9)
        rel = err / scale
        good = rel < 2e-3 and np.all(np.isfinite(out))
        ok &= good
        print(f"{'PASS' if good else 'FAIL'}  {name:28s} seed {seed:3d}  max|err| {err:.2e}  (signal peak {scale:.3f}, rel {rel:.1e})")
sys.exit(0 if ok else 1)
