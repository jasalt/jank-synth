# Findings

## Environment (2026-12-09)

- Use the devenv shell (`devenv shell`, see `devenv.nix`). jank comes from
  `../jank`; nixpkgs is pinned to the same revision as jank's flake, so jank,
  Qt, PortAudio and `target/libdaisysp.so` share glibc 2.42.
- `libdaisysp.so` must be built with the shell's `clang++`. A host-built `.so`
  (Fedora gcc, glibc 2.44) fails to load into Nix jank:
  `GLIBC_2.43 not found`.
- `-L target -ldaisysp` is enough for the JIT. jank resolves `-l` against
  `-L` directories and loads the library into the interpreter.

## M0.1: `cpp/raw` cost of a generated patch

A struct with `daisysp::Oscillator` + `daisysp::Svf`, `init`, a render loop
and a static registration into a C++ registry, compiled with
`(eval (list 'cpp/raw src))` at runtime:

| Compile | Time |
|---|---|
| first | ~63 ms |
| next ones | ~28–30 ms |

`daisysp.h` is in the precompiled header (`:include` in the ns), so the
per-patch cost is just the generated code. **Generating full patch structs is
fine**; no per-node precompiled helpers needed.

Generated code can't be referenced from the same top-level form that declares
it (cljn-qt gotcha). Generated code registers itself (a static initialiser
calls `registry::add(name, factory)`), and jank looks it up by name at runtime.

## M0.2: engine and runtime compiles in AOT binaries

`native/jank_synth/engine.hpp` (drivers, swap, crossfade, scope) and
`patch.hpp` (the interface generated code includes). Tested by
`test/jank_synth/engine_test.jank` in JIT and AOT, with no sound card: offline
render plus the null driver, a C++ thread rendering at real-time pace.
Null driver, 256-frame blocks at 48 kHz with 5 recompile+swaps: 0 xruns,
worst block ~50 µs (JIT) / ~180 µs (AOT, first blocks after a compile).

What it took for live compiles (`eval` of `cpp/raw`) to work in `./run` binaries:

1. **`--runtime dynamic`.** The default static AOT runtime fails with
   `The 'eval' feature is unsupported in a static runtime.` `build.sh` now
   passes `--runtime dynamic` (`RUNTIME=static` to override); the binary then
   links `libLLVM` and `libclang-cpp`.
2. **Include paths.** The binary's JIT gets none of the build's `-I` flags;
   generated code fails with `file not found`. `run` exports
   `CPATH=native:vendor/DaisySP/Source`, which clang honours.
3. **No `inline` globals shared with generated code.** An `inline` registry in
   a header got a second instance in the runtime JIT, so patches compiled at
   runtime registered where the engine couldn't see them (`unknown patch`).
   The registry lives in `target/libjanksynth.so` (`registry.cpp`), built by
   `scripts/env.sh` and linked with `-ljanksynth`. In `./dev` (JIT only) the
   inline version happened to work. The engine's own state stays inline:
   generated code never touches it.

Generated code registers with
`static bool r = jsynth::register_type<patch_v3>("patch_v3");`.

## M0.3: PortAudio on real hardware

`./run demo` played through PortAudio's default device on the Fedora 44 host
(PipeWire), from `devenv shell`. This needed `ALSA_PLUGIN_DIR` pointing at
Nix's PipeWire ALSA plugin (set in `devenv.nix`).

## M0.4: memory per recompile

`./run recompile-bench [n]` compiles n distinct Oscillator→Svf patches at
runtime into the running null driver. Patch objects are freed by `collect!`;
growth is the JIT'd code and compiler state, which can't be unloaded.

| Mode | Recompiles | RSS growth | Per recompile | compile+load |
|---|---|---|---|---|
| JIT (`run-main … -- 100`) | 100 | 5.0 MiB | ~49 KiB | ~14 ms |
| AOT (`./run`) | 100 | 17.8 MiB | ~180 KiB | ~11 ms |
| AOT (`./run`) | 500 | 85.7 MiB | ~175 KiB | ~18 ms |

Growth is linear and doesn't level off. A session with 1000 structural edits
costs ~50 MiB (JIT) to ~170 MiB (AOT). That's acceptable for live use;
parameter changes don't compile and cost nothing. Not measured: why AOT costs
~3.5× more per compile (the dynamic runtime's JIT may keep more per-module
state).

`slurp` returns `""` for `/proc/self/statm` (size 0), so the bench reads it
in C++.

## M0.5: xrun soak

`./run soak [seconds] [recompile-every-s]` plays saw→SVF, sweeps the cutoff
every 100 ms, recompiles every few seconds and fails on any xrun.

- Null driver (VM), 180 s, a recompile every 5 s: 0 xruns, 36 swaps, worst
  block 336 µs of a 5.3 ms budget (256 frames at 48 kHz).
- Real hardware: run `devenv shell -- ./run soak` on the host.

## M0.6: spike UI

`./run spike` / `./dev spike`: cljn-qt window with a cutoff `QDial`,
resonance and pitch sliders, a waveform combo box and a scope
(`cljn-qt.paint` polyline, 512 samples at ~30 fps, triggered on a rising zero
crossing). Dial and sliders write param atomics. The combo box generates,
compiles and swaps a new patch, ~10–12 ms per compile from the GUI thread,
short enough not to stall the UI. `spike-test` drives it offscreen with the null
driver and checks params, recompile, the painted trace and 0 xruns.

Gotchas hit:

- **Qt's `slots` macro** broke `engine.hpp` (a member named `slots`) in JIT
  mode only, where cljn-qt's headers were included first. The shared
  compiler flags now disable these macros with `QT_NO_KEYWORDS`.
- **Integer `/`**: `(/ i (dec n))` with integers truncated to 0, so every
  scope point had x = 0 and the trace drew as a flat line. The test only
  caught it once it checked the trace's vertical span, not just its pixel count.
- `Math/pow` doesn't exist; use `(cpp/std.pow …)` with `cmath` included.
- `slurp` of `/proc/self/statm` returns `""` (M0.4).

## M1: patch compiler

Patches are data (`{:voice [...] :chain [...]}`); `compile.jank` validates
them, assigns live params to slots and fills C++ templates from the node
catalogue into one struct per structure.

`load-patch!` timings (JIT, null driver, VM):

| Case | Time |
|---|---|
| First compile in the process (DaisySP headers parsed) | ~1.1 s |
| New structure (init, acid, supersaw, wind presets) | 12–15 ms |
| Structure compiled before (cache hit) | 0.2–2 ms |
| Same structure, new values (atomics only) | ~0.2 ms |
| `set!` of one live param (validate + atomic) | ~0.12 ms |

Design points that came out of testing:

- **Two param banks.** A recompile swaps patches with a 10 ms crossfade,
  and both patches run during it. If the new patch's live params reused the
  old one's slots, writing the new values would jump the old patch's
  parameters mid-fade. Live params go to slots 8–127 and 136–255
  alternately; the cache is keyed by `[structure bank]`.
- **Note counter, not a trigger flag.** The audio thread can't clear a
  flag safely without a race against the UI. `note-on!` increments slot 3;
  each patch retriggers its envelopes when the counter differs from the last
  one it saw. A freshly swapped-in patch adopts the current counter rather
  than retriggering.
- **Undo coalescing.** Each slider step is a `set!`; consecutive edits of the
  same `[node param]` form one undo step.
- **Compile errors.** A bad template surfaces as a `jank.error_ref` from
  `eval` (clang's diagnostics go to stderr). `load-patch!` turns it into an
  ex-info carrying the generated source and keeps the old patch.

## M2: editor

`./run editor`: toolbar and scope are built imperatively; the node panels are
a `cljn-qt.ui/mount!` view watching the patch state atom, placed inside a
`QScrollArea` with `setWidget`. Static params became checkable buttons rather
than combo boxes (a design choice; `cljn-qt.ui` populates combo items
with `:items`, and `qt/set-items!` does it imperatively). `editor-test` drives it offscreen: sliders, buttons, add,
move, remove, undo, an invalid move (error shown, patch kept), keyboard
notes, preset load, the C++ view, and 0 xruns.

Gotchas hit:

- A jank local named `slots` in `compile.jank` worked in the compiler test
  but broke codegen in the editor test, once Qt headers were loaded (see
  gotchas).
- `:clicked` handlers get no arguments with cljn-qt's default overload; a
  `(fn [_] …)` handler throws an arity error.
- `qt/make` takes `:layout :vbox`, not `[:vbox]`; the vector form is only
  for `cljn-qt.ui` descriptions.
- jank has no `clojure.edn`; presets use `read-string`, whose parse errors
  are `jank.error_ref` with no message. `file-seq` throws "TODO: port"; the
  preset listing uses `std::filesystem` in a `cpp/raw` block.

## M3: polyphony

`{:voices n}` generates a nested `voice_t` struct holding the `:voice` and
`:chain` nodes, an array of `n` of them, and the `:fx` nodes once after it.
Each voice reads its own pitch/gate/velocity/counter from slots `4k..4k+3`.
Live params are shared by all voices: one slider moves every voice's filter.

- Voice allocation is jank code on the control thread. The audio thread
  only sees per-voice slots, so there's nothing to synchronise beyond the
  atomics.
- `compile-test` checks that three sine voices give about √3 times the RMS
  of one, that releasing one of three drops it to about √2, and the
  allocation order. Breaking the LRU rule fails the test.
- A polyphonic patch without a gated node is rejected: every voice would
  play its last pitch forever.
- The param array grew from 256 to 512 floats: 64 for note state, two banks
  of 224. All 512 are copied out of the atomics once per block, which is
  well under a microsecond.

## M3: more DaisySP blocks

Fourteen new catalogue entries took only data, plus two codegen features:
`:state` (extra members, e.g. a per-voice previous-gate flag for striking
physical models on the gate's rising edge) and `:prelude` for fx nodes.

**DaisySP leaves members uninitialised.** `StringVoice` has an empty
constructor and `Init()` never sets `trig_`, so a freshly built patch could
start with `trig_ = true` and pluck a string at 0 Hz before any note
(peak 0.15). `register_type` now builds patches with `new T()` (value
initialisation). Generated patch structs declare no constructor, so that
zeroes the whole object before member constructors run. The struck-source
test (silent before a note, sounds on it, decays after) caught it.

## M3: step sequencer

The sequencer lives in the engine, not in jank: a jank timer at 33 ms
would jitter by a block or more, and GC or a compile could delay it
further. The pattern is a grid of atomics (8 tracks × 64 steps) that
jank writes; playback state is audio-thread only. `render` splits each
block at sequencer events (step start, gate end), so a note starts on its
exact sample: the test finds onsets at 0, 12000 and 18000 within the
attack time. Tempo keeps the fractional remainder of each step, so it
doesn't drift.

Each track owns one voice and overwrites that voice's note slots in the
per-block param snapshot, so the generated patch can't tell sequenced
notes from played ones and needed no change. The track's note counter is
offset by 10⁶ so it never equals a counter the keyboard wrote, which would
hide a retrigger.

## M3: modulation

Modulators are ordinary catalogue entries with role `:mod` and a `:mod`
template that sets `{out}` once per sub-block. When a patch has modulators
the generated sample loop is split into 32-sample sub-blocks; at the top of
each, modulators run, the modulated value of each target param is computed
(`jsynth::mod_lin`/`mod_log` from the slider centre, the summed
`amount × out`, and the param's range), and the target's per-block setter is
re-run with it. Ticks that read a param directly (`{level}`) are pointed at
the modulated local instead. Patches without `:mod` generate exactly the
code they did before.

Modulating on the same scale as the slider matters: a linear ±30 % sweep
of a 20 Hz–16 kHz cutoff is ±4.8 kHz, which is all or nothing around
a 300 Hz centre; in log space it's about ±2 octaves wherever the centre is.

The editor's edit functions had to learn about ids. Default ids are
positional (`:osc`, `:osc-2`), so removing the first oscillator renamed the
second under a modulator pointing at it. With modulators present, edits now
pin numbered ids explicitly before changing the patch, and removing a node
removes the modulators aimed at it.

## M3: samples and the granular player

Samples live in `libjanksynth.so` (`samples.cpp`) as
`std::shared_ptr<std::vector<float>>` in a name → buffer table. A generated
patch copies the pointer in `init` (control thread), so the audio thread
never touches the table or a refcount, and replacing a sample while a patch
plays it frees nothing: the old buffer dies with the patch, which the
control thread deletes. The test replaces a playing sample with one an
octave lower and checks the patch keeps its pitch until `reload!`.

DaisySP's `GranularPlayer` indexes `sample[idxSpeed + idxTransp]` with a
single wrap, so it can read up to one grain past the end. Buffers carry a
cyclic tail of 96000 samples (the longest grain at 192 kHz), not counted in
the length.

The `:sample` param is a new `:text` kind: validated as a plain name and
pasted into C++ as a string literal, so changing it recompiles, like a
static param. A missing sample is a silent buffer, not an error, so a
patch can be loaded before its samples.

AOT caught a dependency the JIT run hid: `samples.jank` used the C++
directory lister defined by a `cpp/raw` in `presets.jank`, which only
resolved when presets happened to be loaded first. The lister now lives in
`samples.cpp`.

## M4: CLAP export

`export.jank` writes a CMake project around the patch's generated C++, the
same text the live engine compiles, so the plugin and the editor run the
same DSP. The wrapper (`native/clap/clap_plugin.cpp`) copies what the engine
does around a patch: the param array layout (note slots, then live params),
processing in 256-sample chunks split at events, the output gain, and voice
allocation ported from `core/pick-voice`. Embedded samples are written as
hex float literals (`%a`), so they are exact; `0f` isn't a valid literal.

Plugin and engine outputs match to 1e-5 (in practice bit for bit) for four
patches. Two things had to line up for that:

- Generated voices arm note detection on their first render, so the
  plugin runs a zero-length `process` right after `init`, as the engine's
  first block does.
- Free-running oscillators carry phase from before the first note. A
  fresh plugin has pitch 0 (440 Hz default) in every voice, while the
  engine kept the previous test's pitches; the test zeroes the note slots.

clap-validator found three real bugs, all fixed:

- **A crash in DaisySP's GranularPlayer.** It reads
  `sample[(uint32_t)(idxSpeed + idxTransp)]` and wraps only upward. When
  speed is above the transposition ratio, the transposition phasor runs
  backwards, the sum goes negative and the index becomes ~4e9. The live
  editor could hit it too (speed slider at 4). `jsynth::granular_player`
  in `patch.hpp` is a copy with a two-way wrap; otherwise unchanged.
- **State didn't round-trip**: loaded values weren't reported. The plugin
  now calls the host's `params.rescan(VALUES)` after loading.
- **Any bytes loaded as state.** State now starts with a magic line and
  `load` rejects anything else.

Exported plugins compile all of DaisySP (about a minute) and are about
280–480 KB.

## M3: parallel paths

Patches stay a list per section rather than becoming a general graph: a
node either processes the previous node's output (as before) or names its
input with `:from`, and `:mix` sums named nodes. This covers parallel
filters, wet/dry splits and multiband-style patches while keeping the
section model, the editor's list layout and validation by position
(`:from` may only name an earlier node of the same section, so there are
no cycles and no cross-voice reads). Codegen stores a node's output in a
local only when something reads it, so patches without `:from`/`:mix`
generate exactly the code they did before. The test checks that a mix of
two paths equals the sum of each path rendered alone (to 1e-6) and that
`:mix {:of [:in]}` equals the dry voice; the export test checks the same
patch through a built plugin.

### VST3 through clap-wrapper

clap-wrapper's VST3 target compiles the wrapper into the plugin itself
(the plugin's `clap_entry` is linked in, so no `.clap` has to sit beside
the `.vst3`). Getting it to build took three tries:

- **VST3 SDK version.** clap-wrapper (v0.9.1 and main) doesn't compile
  against SDK 3.8.1 ("member 'iid' found in multiple base classes"); it
  pins `v3.8.0_build_66`, which works.
- **`-Werror`.** clap-wrapper turns warnings into errors on Linux. With
  gcc, the Nix wrapper's `-Wformat-security` hardening flag then fails
  against the SDK's `-Wno-format`. With clang, `-Wpragma-pack` fails in
  SDK headers. The exported CMakeLists adds `-Wno-error` to
  clap-wrapper's options target and builds with clang.
- **The SDK's hosting examples** need gtk3 (editorhost), so building
  Steinberg's `validator` meant moving editorhost/audiohost aside.

The validator passes all 47 tests on the exported grains, split and
pluck plugins. VST3 has no MIDI CC events, so the wrapper turns each CC,
bend and program change into a "MIDI/controller" param: 130 per MIDI
channel, 16 channels by default, which is about 2100 params next to the
patch's own. The plugin ignores channels, so it answers the wrapper's
`clap.plugin-info-as-vst3/0` extension with one channel, bringing the
count down to 131. The struct is declared in `clap_plugin.cpp` so CLAP-only
builds don't need clap-wrapper's headers. They can't be hidden entirely:
the wrapper builds them whenever the note port offers the MIDI dialect,
and without them a VST3 host can't send the wheel or bend.

## Pitch bend and mod wheel

Both are global, not per voice, so they live in two slots after the
param banks (508 bend in semitones, 509 wheel 0..1; the banks shrank
from 224 to 222 live params to make room). The generated voice code
scales `pitch` by `exp2f(bend / 12)` once per block, so every
pitch-following node (oscillators, physical models, the resonators, key
tracking) bends with no per-node work, and `{wheel}` is a template
variable like `{vel}`, used by the `:wheel` modulator. The CLAP wrapper
writes the same slots from MIDI pitch bend and CC 1, and the export test
sends them as raw MIDI to the plugin while the engine gets
`bend!`/`wheel!`; outputs match to 1e-5, and stubbing the plugin's bend
handling makes the test fail.

## Parameter locks

A lock overrides a live param's slot in the per-block param snapshot
while its step plays. That is the same trick the sequencer uses for note
slots, so the generated patch code doesn't change. Two details:

- The sequencer splits blocks at step boundaries, and a lock is undone
  at the start of the next sub-block by reloading the slot from the
  atomics, so it lasts exactly its step.
- Locks name `[node param]`, but the engine needs a slot, and slots
  change bank on every recompile. `jank-synth.seq` watches the core
  state and rewrites the lock slots whenever the layout changes. The
  test checks this by restarting through the engine directly, so only
  the watch can re-aim them; with the watch disabled it fails.

## Patterns in plugins

The sequencer moved out of `engine.hpp` into `sequencer.hpp`, so an
exported plugin runs exactly the same code. `export_test` renders a
pattern (swing, locks, and keyboard notes on top) through both the plugin
and the engine, and they match sample for sample. The plugin keeps its own
param array untouched and gives the sequencer a per-block copy. That way
locks and sequenced notes never leak into knob values or the state the
plugin saves.

The plugin follows the host transport. The tempo comes from the host. A
start, or a position jump of more than 0.01 beats, calls
`sequencer::locate(beats)`: whole step pairs are counted (swing keeps each
pair at two unswung steps), the remainder lands in the pair's first or
second step, and that step's notes trigger at once. The test starts the
host at beats 0, 0.32, 1.28, 1.32 and 1.5. Under 20% swing these fall in
steps 0, 1, 4, 5 and 6, so it checks which tracks sound and that step 5's
locks apply.

## Pitch above Nyquist turned oscillators into NaN

clap-validator only ever ran on the grains export. Running it on every
export turned up NaN in `param-fuzz-basic` for any patch with an `:osc`.
The cause was note 125 with +48 st detune, about 190 kHz. DaisySP's
PolyBLEP oscillator then has a phase step greater than 1, and its leaky
integrator diverges. The live engine reached the same state, with peaks
around 2e7 before the limiter, when a high note met detune or bend. Voice
pitch, plus the `:osc`/`:fm` detuned frequency, is now capped at 0.45 × the
sample rate. That cap is in the generated code, so plugins get it too.
