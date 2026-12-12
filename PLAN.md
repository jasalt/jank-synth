# jank-daisysp: plan

A live-programmable synthesizer in jank. Patches are jank data. jank turns a
patch into C++ that wires [DaisySP](https://github.com/electro-smith/DaisySP)
blocks, compiles it inside the running process with `cpp/raw`, and swaps it
into the audio callback while sound keeps playing. A Qt UI built on
[cljn-qt](../cljn-qt) shows the patch, generated controls, a scope and a
spectrum. The same generated C++ later becomes a CLAP plugin.

This file was written in the cljn-qt repo; the project lives in the sibling
directory `../jank-daisysp/`.

## Why this demo

It shows what jank does that Python/PySide can't do easily:

- **Native code from data at runtime.** Macros and data transforms produce C++
  that is compiled in-process; no separate build or binding layer.
- **Real-time audio without an interpreter in the loop.** The audio thread runs
  only compiled C++; jank never runs there.
- **Live REPL editing** of patches, node definitions and UI, with the audio
  running.
- **One source for live and plugin.** The plugin export compiles the exact C++
  the live tool ran.

## Decisions

| Topic | Choice | Reason |
|---|---|---|
| DSP library | DaisySP (MIT), git submodule in `vendor/DaisySP` | Self-contained blocks (`Init(sr)`, `Process()`), no allocation, no global state, no files, no exceptions: fits live swapping and plugins |
| Avoid | `DaisySP-LGPL` submodule (e.g. `ReverbSc`) | Keeps everything MIT |
| Not chosen | STK (global sample rate, `rawwaves/` files, exceptions, allocation), libfaust (bundles its own LLVM next to jank's), 64klang (interpreted graph, single global engine) | See the comparison in the cljn-qt session; Faust as a C++ *generator* may come later |
| Audio I/O | PortAudio (installed: `portaudio-2.0` 19) | Simple callback API; keeps Qt Multimedia out |
| UI | cljn-qt, used from `../cljn-qt/src` | Qt never touches audio |
| Plugin format | CLAP first, VST3/AU via clap-wrapper | Plain C ABI, easy to generate |

## Architecture

```
Qt UI (GUI thread) ──► patch atom ──► compile.jank ──► C++ source ──► cpp/raw
      ▲                    │                                            │
      │              param writes (atomics)                  fresh struct patch_vN
      │                    ▼                                            ▼
 scope/spectrum ◄── ring buffer ◄── engine.hpp audio callback ◄── atomic swap + crossfade
                                    (PortAudio thread, C++ only)
```

- **Patch:** jank data, for example
  `{:voice [:osc {:shape :saw}] :chain [[:svf {:cutoff 800 :res 0.3}] [:overdrive {:drive 0.4}]]}`.
- **Node catalogue (`nodes.jank`):** per node type the DaisySP class, its
  `Init` call, setters for each parameter (range, default, unit), and inputs and
  outputs. All other code reads this table.
- **Generated C++:** one struct per compile with a fresh name (`patch_v12`).
  Contents: one member per DaisySP object, `init(float sr)`, `process(const
  float* in, float* out, int n)`, and an array of `std::atomic<float>` params
  read once per block.
- **Engine (`native/engine.hpp`, fixed C++):** PortAudio stream, patch pointer
  swapped at block start, ~10 ms crossfade old → new, lock-free ring buffer for
  scope/spectrum, note and trigger queue (lock-free, GUI → audio).
- **Parameter changes** write atomics only. Structural changes recompile.
- **Old patch versions** stay loaded (code can't be unloaded). Fine for
  sessions; document it.

## Layout

```
jank-daisysp/
  PLAN.md                     # this file
  dev, build.sh, run          # adapted from cljn-qt (see below)
  vendor/DaisySP              # submodule, built as a shared library
  native/engine.hpp           # audio engine, ring buffers, swap, params
  src/jank_daisysp/
    nodes.jank                # node catalogue
    compile.jank              # patch -> C++ -> cpp/raw -> swap
    engine.jank               # start!/stop!, set-param!, note!, meters
    ui.jank                   # Qt UI
    export.jank               # later: CLAP project from a patch
  examples/jank_daisysp/      # demo programs and dev entry points
  patches/                    # EDN patches
  test/jank_daisysp/
```

## Build setup

Copy the approach of `../cljn-qt/dev`, `build.sh` and `run`:

- jank flags: `-I src -I native -I ../cljn-qt/src`,
  `--module-path src:examples:test:../cljn-qt/src`.
- Qt flags from `pkg-config --cflags --libs Qt6Widgets`, PortAudio from
  `pkg-config portaudio-2.0`.
- DaisySP: its CMake builds a **static** library. Build a shared
  `target/libdaisysp.so` instead (compile `vendor/DaisySP/Source/**/*.cpp` with
  `-fPIC -O2 -shared`), then pass `-I vendor/DaisySP/Source -L target -ldaisysp`.
  JIT needs the `.so` (check `LD_LIBRARY_PATH`/rpath).
- Keep cljn-qt's Nix/system-loader workaround from its `build.sh` (the
  `target/jank-sys` wrapper) if jank is the Nix build.
- `./dev <name>` runs `jank-daisysp.dev-<name>` in JIT mode with nREPL, as
  cljn-qt's `examples/cljn_qt/dev_counter.jank` does
  (`(reset! qt/nrepl-start nrepl/background-main)`).

## Milestones

### M0: spike (answer the risks first)

Oscillator → SVF → speakers, one Qt dial for cutoff, a scope, recompile from
the REPL. Measure and record in `docs/findings.md`:

1. Time for `cpp/raw` of a generated patch that includes DaisySP headers.
   If it's seconds, precompile per-node helpers and generate only wiring.
2. Calling a jank-compiled C++ function from the PortAudio callback thread:
   no crashes, no GC involvement, no xruns over a few minutes.
3. Loading `libdaisysp.so` in both JIT (`./dev`) and AOT (`./run`).
4. Memory growth per recompile.

Stop and revise the plan if 1 or 2 fail.

### M1: engine and compiler

- `nodes.jank` with oscillator, SVF, ladder, ADSR, overdrive, delay, limiter.
- `compile.jank`: chain patches, validation with clear `ex-info` errors (unknown
  node, param out of range) before any C++ is produced. A C++ compile error
  keeps the old patch playing and is reported with the generated source.
- `engine.jank`: `start!`, `stop!`, `set-param!`, `note-on!`/`note-off!`,
  `load-patch!`, crossfade swap.
- Tests: codegen output for small patches (no audio), validation errors,
  offline render of N samples to a buffer and check it's non-silent and finite.

### M2: Qt UI

Using cljn-qt (`ui/mount!` from the patch atom):

- Patch view: node list, add/remove/reorder, type and parameter editors.
- Controls generated from the catalogue: `QDial`/`QSlider`/`QDoubleSpinBox`;
  writes go to atomics, not recompiles.
- Scope and spectrum: `paint/make` display lists from ring-buffer snapshots at
  ~30–60 fps; move to a C++ `paintEvent` (`defwidget`) if it's too slow.
- Computer keyboard as piano via `qt/on-event!`.
- Panel showing the generated C++ and compile errors.
- Presets as EDN files; undo as a vector of past patches.

### M3: rich content

- Polyphony (voice count in the patch; jank generates the voice array and
  allocator).
- Graphs, not just chains (mixers, parallel paths, modulation routing).
- Drum machine: `AnalogBassDrum`, `SynthSnareDrum`, `HiHat`, step sequencer as
  jank data driven by the engine's sample clock.
- Physical modelling: `StringVoice`, `ModalVoice`, `Resonator`,
  `KarplusString`.
- Effects: `Wavefolder`, `Chorus`, `Flanger`, `Phaser`, `DelayLine`.
- Granular: `GranularPlayer` on a WAV loaded off the audio thread
  (cljn-qt `task/start!`).
- MIDI input (ALSA or RtMidi).

### M4: CLAP export

- `export.jank` writes a CLAP plugin project: the generated patch C++, a fixed
  CLAP wrapper (params from the catalogue, note events, `activate` calls
  `init(sr)`), CMake, DaisySP sources. No jank runtime in the plugin.
- clap-wrapper for VST3/AU.
- Test: render the same input offline with the live engine and the built
  plugin; outputs must match.

## Constraints and gotchas

- **Never run jank on the audio thread.** No allocation, locks, exceptions or
  I/O there. GUI → audio only via atomics and lock-free queues.
- **C++ names can't be redefined:** every compile gets a fresh struct name.
- A macro can't declare C++ with `cpp/raw` and use it in the same expansion;
  emit declarations and uses as separate top-level forms or dispatch at
  runtime (`../cljn-qt/docs/clojurenative-gotchas.md`).
- Read `../cljn-qt/docs/clojurenative-gotchas.md` and `clojurenative-issues.md` before writing
  jank: `catch :default` doesn't bind, `format` uses `{}`, `cpp/new` allocates
  on the GC heap, Qt macros break closures capturing `signals`/`slots`/`emit`.
- cljn-qt threading rules: `../cljn-qt/docs/qt-api/threads.md` (GUI thread owns
  Qt objects; `later!`/`gui` to hand back results).
- DaisySP is `float`-based; most blocks need `Init(sample_rate)` before use and
  some have fixed compile-time buffer sizes (`DelayLine<float, N>`).

## Open questions

- Does `cpp/raw` code compiled after audio starts see the same `libdaisysp`
  symbols as the engine? (Check in M0.)
- Sample rate and block size: take from the device; re-`init` patches on
  change.
- Should Faust-generated C++ become a second patch source later?
