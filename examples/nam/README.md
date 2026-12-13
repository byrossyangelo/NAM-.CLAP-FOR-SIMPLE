# Neural Amp Modeler for MPC Simple

Runs `.nam` amp/pedal captures as an MPC Simple effect.

## Why this isn't a straight "port"
The Neural Amp Modeler repo you have is the **Python trainer**. The real-time
code for the NAM plugins is a separate C++ project (NeuralAmpModelerCore) that
wasn't in the upload (and I couldn't download it), so the inference engine here
(`nam_core.h`) is **written from the `.nam` format** as the trainer exports it,
not copied. It is checked against an independent numpy implementation (below).

## Install
1. Build (Linux/WSL, `gcc-aarch64-linux-gnu`, `g++-aarch64-linux-gnu`, CMake 3.17+):
   `cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-mpc.cmake -DCMAKE_BUILD_TYPE=Release && cmake --build build --target nam`
   then `tools/check_unit_libs.sh build/clap/NeuralAmpModeler.clap`
2. Copy `NeuralAmpModeler.clap` to `MPC-Simple/Plugins/` on the SD card.
3. Put your models in `MPC-Simple/Plugins/nam_models/*.nam` (subfolders OK).
4. Restart MPC Simple. "Neural Amp Modeler" appears in the effect lists.

The model list is read at startup, sorted by name; MODEL picks from it (a saved
project stores the *position*, so adding/removing files can shift it).

## Settings
MODEL, INPUT, OUTPUT, GATE (OFF at minimum), BASS/MID/TREBLE, LEVEL (Normalize
sets the model to -18 dB using the file's `loudness` metadata).
Mono in ((L+R)/2), dual-mono out. Passes audio through until a model is ready.

## Supported models
WaveNet (classic and current exports: gated/blended, bottleneck, layer/head 1x1,
LeakyReLU/Tanh/ReLU/SiLU/...), LSTM, Linear. Unsupported (shows an error on the
page, model is skipped): FiLM, grouped convs, condition_dsp, slimmable/packed
WaveNets, WaveNet `head` blocks, ConvNet, Sequential.
Models at 48 kHz (typical) are resampled from/to the unit's 44.1 kHz
(64-tap Kaiser sinc; +-0.05 dB to 19 kHz, aliases < -90 dB). Added latency ~1.5 ms.

## Tests (run on x86; `examples/nam/tests/`)
- `gen_ref.py` + `compare.py`: random WaveNets (old/new keys, gated, blended,
  head1x1, bottleneck, odd channel counts), LSTM and Linear vs numpy, random
  block sizes: max error ~1e-6.
- The repo's own exported identity models (`wavenet_standard.nam`) reproduce the input to 6e-8.
- `test_plugin.cpp`: whole plugin, threads, 44.1k path, live model swap, under ASan/UBSan.

## Not verified
Nothing here has run on an MPC Sample or been cross-compiled (no aarch64
toolchain in my sandbox). Standard WaveNet cost measured on x86 with 128-bit
vectors: ~5-9% of a core; on the unit's Cortex-A55 expect several times that
(my estimate 15-35%). Try lighter models (feather/lite/nano) first.
