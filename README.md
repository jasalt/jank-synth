# jank-synth

A live-programmable synthesizer in [jank](https://jank-lang.org), the native
Clojure dialect on LLVM. jank generates C++ that wires
[DaisySP](https://github.com/electro-smith/DaisySP) blocks, compiles it
in-process with `cpp/raw` and swaps it into the running audio callback without
a dropout. The audio thread runs only compiled C++. Everything else (patches,
UI, parameters) can be edited from the REPL while sound plays. The UI is built
with **[jank-qt](https://github.com/jasalt/jank-qt)**, Qt 6 Widgets bindings
for jank.


[Screencast_20261210_001618.webm](https://github.com/user-attachments/assets/9caf0b98-aec0-49f5-a76c-456b8e0e3931)


**Status: early prototype (milestone M0 of [PLAN.md](PLAN.md)).** The audio
engine, live recompiles and a spike UI work and are tested on Fedora 44 with
PipeWire. Patches are still hand-written C++ strings; the patch compiler
(patches as jank data) is next. See [TODO.md](TODO.md).

## Requirements

- Linux x86_64. Tested on Fedora 44 Workstation (Wayland, PipeWire).
- [Nix](https://nixos.org/download) and [devenv](https://devenv.sh/getting-started/).
  The devenv shell provides jank, Qt 6, PortAudio and clang on one glibc.

### Dependencies

| Dependency | Where | Used for |
|---|---|---|
| [jank](https://github.com/jank-lang/jank) | sibling checkout `../jank` | The compiler. devenv builds it from source (`devenv.yaml` input), so the first `devenv shell` takes a long time |
| **[jank-qt](https://github.com/jasalt/jank-qt)** | sibling checkout `../jank-qt` | The Qt UI (`jank-qt.core`, `jank-qt.paint`, `jank-qt.native`). Loaded from source via `--module-path`; override the location with `JANK_QT_SRC=/path/to/jank-qt/src` |
| [DaisySP](https://github.com/electro-smith/DaisySP) | git submodule `vendor/DaisySP` | DSP blocks, built into `target/libdaisysp.so` |
| PortAudio, Qt 6 | devenv shell | Audio output, widgets |

Clone all three repositories side by side:

```sh
mkdir jank-work && cd jank-work
git clone --recurse-submodules https://github.com/jank-lang/jank.git
git clone https://github.com/jasalt/jank-qt.git
git clone --recurse-submodules https://github.com/jasalt/jank-synth.git
cd jank-synth
devenv shell            # first time: builds jank
```

Tested with jank `main` at `15a4be957` and jank-qt at `1fdd518` (2026-12). jank is pre-alpha; other
revisions may break things (see [docs/gotchas.md](docs/gotchas.md)).

If you cloned without `--recurse-submodules`, run
`git submodule update --init vendor/DaisySP`.

## Run the UI demo

![spike UI: scope, cutoff dial, resonance/pitch sliders, waveform selector](docs/spike.png)

From the `jank-synth` directory, in your desktop session (it needs a display
and a PipeWire server):

```sh
devenv shell -- ./run spike
```

The first run builds `target/libdaisysp.so`, `target/libjanksynth.so`, a
precompiled header and the `target/spike` binary, which takes a minute or two.
Later runs start immediately unless sources changed.

You get a saw wave through a state-variable lowpass filter:

- **Cutoff** dial (40 Hz–12 kHz), **Resonance** and **Pitch** sliders. These
  write parameter atomics read by the audio thread; nothing recompiles.
- **Waveform** (saw, square, triangle, sine). Each change generates a new C++
  patch, compiles it in-process (~10 ms) and crossfades it in while audio
  keeps playing.
- The **scope** shows the last 512 output samples at ~30 fps.
- The **status line** shows the driver, sample rate, swap count, xruns, worst
  audio block time and the last compile time.

The terminal prints `driver: :portaudio` when audio is going to your sound
card. If it prints `driver: :null`, PortAudio found no device and the demo is
silent; see [Troubleshooting](#troubleshooting).

### Live-edit it from your editor

```sh
devenv shell -- ./dev            # same UI, JIT mode, with an nREPL server
```

Connect your editor (CIDER, Calva, Conjure, …) to the nREPL port jank prints,
then evaluate forms in the `jank-synth.spike` namespace while it plays:

```clojure
(in-ns 'jank-synth.spike)

;; Redraw the scope in a different colour: takes effect on the next frame.
(defn draw-scope [_id w h]
  (let [s (:scope @ui-state) n (count s) mid (/ h 2.0)]
    [[:background "#1a1020"]
     [:polyline "#ffb000" 2
      (map-indexed (fn [i x] [(* w (/ (double i) (dec n))) (- mid (* mid 1.8 x))]) s)]]))

;; Change the generated C++: add a second detuned oscillator, then pick a
;; waveform in the UI (or call recompile!) to hear it.
(defn patch-src [name wave]
  (str "namespace jsynth::gen { struct " name " : jsynth::patch {\n"
       "  daisysp::Oscillator a, b; daisysp::Svf svf;\n"
       "  void init(float sr) override {\n"
       "    for(auto *o : {&a, &b}) { o->Init(sr); o->SetAmp(0.5f);\n"
       "      o->SetWaveform(daisysp::Oscillator::" wave "); }\n"
       "    svf.Init(sr);\n"
       "  }\n"
       "  void process(float const *p, float *out, int n) override {\n"
       "    a.SetFreq(p[0]); b.SetFreq(p[0] * 1.007f); svf.SetFreq(p[2]); svf.SetRes(p[3]);\n"
       "    for(int i = 0; i < n; ++i) { svf.Process(a.Process() + b.Process()); out[i] = p[1] * svf.Low(); }\n"
       "  }\n"
       "};\n"
       "static bool r_" name " = jsynth::register_type<" name ">(\"" name "\"); }\n"))
(recompile!)

(jank-synth.engine/set-param! 1 0.15)   ; level
(jank-synth.engine/stats)
```

## Other programs

All run as `devenv shell -- <command>` from the project directory.

| Command | What it does |
|---|---|
| `./run spike` | The UI demo above (AOT build) |
| `./dev [name]` | JIT mode with nREPL; runs `jank-synth.dev-<name>`, default `spike` |
| `./run demo [seconds]` | Terminal-only: compiles a saw patch, plays a 4 s arpeggio, prints stats |
| `./run soak [seconds] [every]` | Xrun soak: plays for 180 s, recompiling every 5 s; exits 1 on any xrun |
| `./run recompile-bench [n]` | Memory and time per live recompile (n = 100) |
| `./run-tests` | Builds and runs all tests, headless (offscreen Qt, null audio driver) |
| `./build.sh <name>` | Force a build. `OPT=0..3` (default 2), `RUNTIME=dynamic\|static` (default dynamic) |

`./run <name>` builds `target/<name>` from `examples/jank_synth/` or
`test/jank_synth/` when sources are newer, then runs it. Add `--build-only`
to only build. Set `JSYNTH_DRIVER=portaudio|null|auto` (default `auto`) to
choose the audio driver for `spike`, `demo` and `soak`.

## Troubleshooting

**`driver: :null`, no sound.** PortAudio couldn't open the default device,
and `auto` fell back to the silent null driver. Force PortAudio to see the
error:

```sh
JSYNTH_DRIVER=portaudio devenv shell -- ./run demo
```

- `cannot open libasound_module_pcm_pipewire.so`: `ALSA_PLUGIN_DIR` isn't
  set. It comes from `devenv.nix`; make sure you're in `devenv shell`.
- `Unanticipated host error`: no PipeWire server in this session (SSH, VM,
  container). Run from your desktop login.

**ALSA/JACK messages on stderr** (`cannot find card '0'`,
`jack server is not running`) come from PortAudio probing devices. They're
harmless if the driver line says `:portaudio`.

**`run inside 'devenv shell'`.** The scripts need devenv's jank, Qt and
libraries; host-built ones don't load into Nix jank (glibc mismatch).

**Running a built binary directly** (not through `./run`): set
`CPATH=$PWD/native:$PWD/vendor/DaisySP/Source` first. Live recompiles inside
the binary need it to find headers.

More: [docs/gotchas.md](docs/gotchas.md).

## How it works

```
Qt UI (GUI thread) ── params ──► std::atomic<float>[256] ──┐
        │                                                  ▼
        └─ structure change ─► C++ source ─► cpp/raw ─► patch_vN ─► atomic swap + 10 ms crossfade
                                                                   │
scope ◄── ring buffer ◄── PortAudio callback (C++ only) ◄──────────┘
```

- **`native/jank_synth/engine.hpp`**: PortAudio, null and offline drivers;
  current/pending patch with crossfade; retired patches handed back through a
  lock-free queue and freed off the audio thread; scope ring buffer; stats.
- **`native/jank_synth/patch.hpp`**: what generated code includes: the
  `jsynth::patch` base (`init(sr)`, `process(params, out, n)`) and
  `register_type<T>(name)`. The registry itself lives in
  `target/libjanksynth.so`, so AOT binaries and code compiled at runtime
  share it.
- **`src/jank_synth/engine.jank`**: the control API: `start!`, `stop!`,
  `compile-cpp!`, `load!`, `set-param!`, `scope`, `stats`, `render!`.
- Every compile gets a fresh struct name (`spike_v12`), because C++ names
  can't be redefined. Old code stays loaded: ~50 KiB (JIT) to ~175 KiB (AOT)
  per recompile.

AOT binaries use jank's `--runtime dynamic`, which includes Clang/LLVM, so
the live compiles work there as in the REPL.
Measurements: [docs/findings.md](docs/findings.md).

## Using the engine from a REPL

```clojure
(require '[jank-synth.engine :as e])

(e/start!)                      ; PortAudio, falling back to :null
(e/set-param! 0 220)            ; param 0: frequency
(e/set-param! 1 0.3)            ; param 1: level

(def p (e/next-name! "sine"))   ; fresh C++ name per compile
(e/compile-cpp!
  (str "namespace jsynth::gen { struct " p " : jsynth::patch {
          daisysp::Oscillator osc;
          void init(float sr) override { osc.Init(sr); osc.SetAmp(1.0f); }
          void process(float const *p, float *out, int n) override {
            osc.SetFreq(p[0]);
            for(int i = 0; i < n; ++i) out[i] = p[1] * osc.Process();
          }
        };
        static bool r_" p " = jsynth::register_type<" p ">(\"" p "\"); }"))
(e/load! p)                     ; crossfades in at the next block

(e/set-param! 0 330)            ; parameter change: no recompile
(e/stats)
(e/stop!)
(e/render! 48000)               ; while stopped: offline, => {:peak … :rms … :finite? …}
```

Use an nREPL client. jank's terminal REPL reads piped input line by line, so
multi-line forms fail there.

## Layout

```
examples/jank_synth/  spike (UI), demo, soak, recompile_bench, dev_spike
native/jank_synth/    engine.hpp, patch.hpp, registry.cpp
src/jank_synth/       engine.jank
test/jank_synth/      engine_test, spike_test
docs/                 findings.md (measurements), gotchas.md (pitfalls)
vendor/DaisySP        submodule
scripts/env.sh        compiler flags; builds target/*.so
```

## License

DaisySP is MIT licensed (`vendor/DaisySP/LICENSE`). The LGPL parts of DaisySP
(`DaisySP-LGPL`) are deliberately not used.
