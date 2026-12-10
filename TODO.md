# jank-synth: TODO

Project name: **jank-synth** (namespaces `jank-synth.*`, files `src/jank_synth/`).
Plan: [PLAN.md](PLAN.md). Findings: [docs/findings.md](docs/findings.md).
Gotchas: [docs/gotchas.md](docs/gotchas.md).

## Guidelines

- Clojure-idiomatic, REPL-friendly code: patches and node specs are plain
  data, pure functions transform them, side effects live in a few `!` fns,
  state in `defonce` atoms, handlers passed as vars (`#'view`) so
  redefinition takes effect live.
- Showcase jank C++ interop: generated C++ compiled in-process with
  `cpp/raw`, DaisySP called directly, jank-qt UI on top.
- Mix performance and interactivity: the audio thread runs only compiled
  C++; everything else (patches, UI, nodes) is editable from the REPL while
  sound plays.
- Atomic commits, one concern each.

## Environment

- [x] devenv like ../jank-qt (`devenv.nix`, `devenv.yaml`, same nixpkgs pin
      and `../jank` input) plus PortAudio and clang
- [x] `scripts/env.sh`, `dev`, `build.sh`, `run`; builds `target/libdaisysp.so`
- [x] DaisySP submodule in `vendor/DaisySP` (LGPL submodule not initialised)

## M0: spike

- [x] `cpp/raw` timing for a generated DaisySP patch (~30 ms, see findings)
- [x] engine.hpp: PortAudio stream + null/offline driver, patch registry, swap
      (`native/jank_synth/`, `src/jank_synth/engine.jank`, `./run-tests`)
- [ ] audio callback calling generated code, minutes without xruns
      (null driver: 0 xruns over 180 s with 36 swaps; `./run soak` on the
      host with PortAudio still to do)
- [x] libdaisysp.so in AOT (`./run`): needs `--runtime dynamic`, see findings
- [x] memory growth per recompile (~49 KiB JIT, ~175 KiB AOT, linear;
      `./run recompile-bench`)
- [x] spike UI: dial for cutoff + scope (`./run spike`, `./dev spike`,
      `spike-test` renders it offscreen to `target/spike.png`)

## M1: engine and compiler

- [x] `nodes.jank`: osc, noise, svf, ladder, adsr, overdrive, delay, limiter
      as data (class, C++ templates, params with kind/default/range)
- [x] `compile.jank`: validation with `ex-info` + `:path` before any C++,
      slot layout (two banks so a fading-out patch keeps its values),
      codegen
- [x] `core.jank`: `load-patch!` (values only when the structure is
      unchanged, compiled-code cache), `set!`, `note-on!`/`note-off!`
      (pitch, gate, velocity, note counter in slots 0–3)
- [x] C++ compile errors keep the old patch; ex-info carries the source
- [x] tests: codegen, validation, offline render of every node, pitch,
      ADSR release/retrigger, live params, cache (`compile-test`)

## M2: Qt UI

- [x] editor (`./run editor`, `./dev editor`): node panels as a
      `jank-qt.ui` view of the patch, sliders (live) and buttons (static)
      from the catalogue, add/move/remove, scope, stats, errors, C++ view
- [x] computer keyboard as piano
- [x] presets as EDN in `patches/` (load/save/list/delete), undo/redo with
      coalesced slider drags
- [x] tests: `presets-test`, `editor-test` (offscreen, `target/editor.png`)
- [x] spectrum view (engine FFT of the scope ring, log bands; editor toggle)
- [x] keys typed into the preset name box don't play notes: Qt delivers
      them to the focused line edit, which accepts them (checked with real
      key events in `editor-test`)

## M3: rich content

- [x] polyphony: `:voices` 1–16, nested `voice_t` array in the generated
      struct, voice allocation in jank (reuse same note, LRU free voice,
      steal oldest), `note-off!` per note
- [x] `:fx` section run once on the voice sum; limiter on the sum
- [x] editor: voices spin box, section headings, chain ⇄ fx button
- [x] modulation routing: `:mod` section, `:lfo` and `:env` sweeping any
      live param by a fraction of its range, per voice or on the fx sum,
      32-sample sub-blocks; editor section with target buttons
- [x] graphs: parallel paths (`:from` an earlier node or `:in`) and `:mix`
      (`:of` up to 4); editor input/mix rows; plain chains generate the
      same code as before
- [x] modulation sources: velocity, key tracking
- [x] modulation sources: mod wheel (`:wheel`, CC 1); pitch bend on every
      voice (controller slots 508/509 after the banks; engine and plugin)
- [x] more DaisySP blocks: fm, string, modal, kick, snare, hihat; chorus,
      flanger, phaser, tremolo, wavefolder, bitcrusher
- [x] resonator / Karplus-Strong as processors (excited by the chain input;
      test checks the ring's period by autocorrelation)
- [x] step sequencer driven by the sample clock (engine.hpp `sequencer`,
      `jank-synth.seq`, editor grid; test checks onsets to the sample)
- [x] sequencer swing (engine step lengths alternate; editor Swing %)
- [x] save patterns with presets (`:pattern` key; editor saves/restores the grid)
- [x] sequencer parameter locks (`:locks`, up to 4 per step, in the engine;
      re-aimed when a recompile moves the params to the other bank)
- [x] editor UI for locks (lock lane under the grid: node/param picker, per-step box + slider)
- [x] MIDI input (ALSA sequencer client in libjanksynth, `jank-synth.midi`
      pump!/learn!, editor pumps per tick; tested with injected events.
      Untested against a real device: the sandbox has no /dev/snd/seq)
- [x] MIDI: pitch bend and mod wheel routed into patches
- [x] MIDI learn from the UI (learn button per slider; `midi/arm!`)
- [x] save CC mappings (midi.edn, saved on change, loaded at editor start)
- [x] granular player on a loaded WAV (samples in libjanksynth as
      shared_ptr buffers patches hold; samples/ dir loaded by the editor)
- [x] sample loading in the background (jank-qt task/start!; status line shows progress, patch reloads when done)

## M4

- [x] `export.jank`: patch -> CMake CLAP project (generated C++, param
      header, embedded samples, fixed wrapper `native/clap/clap_plugin.cpp`)
- [x] `./run export-clap <preset> [name]`
- [x] test: plugin and live engine render the same notes/automation to 1e-5
      (acid, poly with stealing + mod + fx, struck string, granular)
- [x] clap-validator passes (run by the test when installed)
- [x] VST3 via clap-wrapper (optional, self-contained; Steinberg validator
      passes 47/47, checked by hand)
- [x] VST3 MIDI CC params cut from ~2100 to 131 (one MIDI channel via the
      wrapper's `clap.plugin-info-as-vst3` extension)
- [ ] AU (macOS) via clap-wrapper
- [x] export the step sequencer pattern (host transport: tempo, position, loops)
- [ ] plugin GUI (none now; hosts show generic param sliders; options in docs/vst-ui.md)
- [ ] try in a real host (Bitwig/Reaper): needs the user
