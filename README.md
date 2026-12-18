# jank-synth

A live-programmable synthesizer in [jank](https://jank-lang.org), the native
Clojure dialect on LLVM. jank generates C++ that wires
[DaisySP](https://github.com/electro-smith/DaisySP) blocks, compiles it
in-process with `cpp/raw` and swaps it into the running audio callback without
a dropout. The audio thread runs only compiled C++. Everything else (patches,
UI, parameters) can be edited from the REPL while sound plays. The UI is built
with **[cljn-qt](https://github.com/jasalt/cljn-qt)**, Qt 6 Widgets bindings
for jank.


[Screencast_20261210_001618.webm](https://github.com/user-attachments/assets/9caf0b98-aec0-49f5-a76c-456b8e0e3931)


**Status: prototype (milestones M0–M3 and CLAP export from M4 of
[PLAN.md](PLAN.md)).** Patches are jank data compiled to C++ at runtime. A
patch editor, polyphony, 31 node types, parallel paths, modulation, a granular player,
MIDI input, a step sequencer, CLAP plugin export, presets,
undo and a computer-keyboard piano work and are tested headless. Tested on
Fedora 44 with PipeWire. See [TODO.md](TODO.md).

## Requirements

- Linux x86_64. Tested on Fedora 44 Workstation (Wayland, PipeWire).
- [Nix](https://nixos.org/download) and [devenv](https://devenv.sh/getting-started/).
  The devenv shell provides jank, Qt 6, PortAudio and clang on one glibc.

### Dependencies

| Dependency | Where | Used for |
|---|---|---|
| [ClojureNative](https://github.com/clojurenative/clojurenative) (formerly jank) | sibling checkout `../clojurenative` | The compiler. devenv builds it from source (`devenv.yaml` input), so the first `devenv shell` takes a long time |
| **[cljn-qt](https://github.com/jasalt/cljn-qt)** | sibling checkout `../cljn-qt` | The Qt UI (`cljn-qt.core`, `cljn-qt.paint`, `cljn-qt.native`). Loaded from source via `--module-path`; override the location with `CLJN_QT_SRC=/path/to/cljn-qt/src` |
| [DaisySP](https://github.com/electro-smith/DaisySP) | git submodule `vendor/DaisySP` | DSP blocks, built into `target/libdaisysp.so` |
| PortAudio, Qt 6 | devenv shell | Audio output, widgets |

Clone all three repositories side by side:

```sh
mkdir jank-work && cd jank-work
git clone --recurse-submodules https://github.com/clojurenative/clojurenative.git
git clone https://github.com/jasalt/cljn-qt.git
git clone --recurse-submodules https://github.com/jasalt/jank-synth.git
cd jank-synth
devenv shell            # first time: builds jank
```

Tested with jank `main` at `15a4be957` and cljn-qt at `0879b99` (2026-12). jank is pre-alpha; other
revisions may break things (see [docs/gotchas.md](docs/gotchas.md)).

If you cloned without `--recurse-submodules`, run
`git submodule update --init vendor/DaisySP`.

## Run the patch editor

![patch editor: toolbar, scope and spectrum, step grid, node panels with sliders and MIDI learn](docs/editor.png)

From the `jank-synth` directory, in your desktop session (it needs a display
and a PipeWire server):

```sh
devenv shell -- ./run editor          # or: ./run editor acid
```

The first run builds `target/libdaisysp.so`, `target/libjanksynth.so`, a
precompiled header and the `target/editor` binary, which takes a few
minutes. Later runs start immediately unless sources changed. The terminal
prints `driver: :portaudio` when audio goes to your sound card; `driver:
:null` means no device was found and it's silent (see
[Troubleshooting](#troubleshooting)).

- **Play** with the computer keyboard: `A W S E D F T G Y H U J K` are C to
  C, `Z`/`X` shift the octave. **Voices** sets the polyphony (1–16).
- Each **node panel** has controls generated from the node catalogue.
  Sliders change parameters through atomics read by the audio thread;
  nothing recompiles. Buttons for structural options (oscillator shape,
  filter mode) and **↑ ↓ ✕ / Add** generate a new C++ patch, compile it
  in-process (~15 ms) and crossfade it in while sound keeps playing.
- **Presets** are EDN files in `patches/`. **Load**, or type a name and
  **Save**. **Undo/Redo** cover every edit; dragging one slider is a
  single undo step.
- **C++** shows the generated source. Invalid edits (a limiter before a
  filter, say) show an error and leave the old patch playing.
- The **step grid** has four rows of 16 steps; row *i* plays voice *i*, at
  the MIDI note in its box. Click cells, then **Play**. Set **Voices** to 4
  or more so every row has a voice (try the `drums` or `pluck` preset).

### Live-edit it from your editor

```sh
devenv shell -- ./dev            # same editor, JIT mode, with an nREPL server
```

Connect your editor (CIDER, Calva, Conjure, …) to the nREPL port jank prints
and change the patch as data. The window follows.

```clojure
(require '[jank-synth.core :as synth])

(synth/load-patch!
  {:voices 4
   :voice [[:osc {:shape :saw}]
           [:osc {:shape :saw :detune 0.1}]]
   :chain [[:ladder {:cutoff 700 :res 1.2}]
           [:adsr {:attack 0.002 :decay 0.2 :sustain 0.3 :release 0.2}]]
   :fx [[:delay {:time 0.3 :feedback 0.4 :mix 0.3}]
        [:limiter {:gain 0.5}]]})
;; => {:name "patch_v5", :recompiled? true, :ms 14.2}

(synth/set! :ladder :cutoff 2000)    ; live param: no recompile
(synth/set! :osc :shape :square)     ; static param: recompile + crossfade
(doseq [n [57 60 64]] (synth/note-on! n))   ; a chord
(synth/note-off! 60)                 ; release one note
(synth/note-off!)                    ; release all
(synth/undo!)
(println (synth/source))             ; the generated C++
```

The scope and spectrum are vars too: `(in-ns 'jank-synth.ui)` and
redefine `draw-scope` or `draw-spectrum` to change them on the next
frame. The spectrum (20 Hz–20 kHz, 0 to −90 dB, lines at 100 Hz, 1 kHz
and 10 kHz) comes from `(e/spectrum bands)`, a 2048-point FFT of the
output ring buffer.

## Patches

A patch is a map:

| Key | Meaning |
|---|---|
| `:voices` | Polyphony, 1–16 (default 1). With more than one, `:chain` needs an `:adsr` so idle voices are silent |
| `:voice` | Source nodes, summed. Per voice |
| `:chain` | Process nodes in order. Per voice |
| `:fx` | Process nodes in order, run once on the sum of all voices (delay, overdrive). Nodes that follow the note (`:adsr`) can't go here |
| `:mod` | Modulators, each sweeping one live param of another node (see below) |

A node is `[type params]`. Unset params take the catalogue default; `:id`
names a node (default: its type, then `:osc-2`, …). A limiter always runs
on the summed output and must come last: at the end of `:fx`, or of
`:chain` if there's no `:fx`. Notes go to the least recently used free voice;
when all are busy the oldest note is stolen. `(synth/catalogue)` lists the
nodes:

Sources (`:voice`):

| Node | Params |
|---|---|
| `:osc` | `:shape` saw/square/triangle/sine, `:detune` semitones, `:level`, `:pw` |
| `:noise` | `:level` |
| `:fm` | two-operator FM: `:ratio`, `:index`, `:detune`, `:level` |
| `:string` | plucked string model: `:structure`, `:brightness`, `:damping`, `:level` |
| `:modal` | struck bar/bell model: `:structure`, `:brightness`, `:damping`, `:level` |
| `:kick`, `:snare`, `:hihat` | drums at their own `:freq` (not the note); `:decay`, `:tone`/`:snappy`/`:noise`, `:level` |
| `:granular` | granular player: `:sample` name, `:speed` (negative plays backwards), `:grain` ms, `:transpose`, `:track` (how far pitch follows the note), `:level` |

String, modal and drums are struck on each note and decay by themselves; an
`:adsr` with long release lets them ring.

The granular player reads a named sample. The editor loads every WAV in
`samples/` at startup on a background thread, so long files don't hold
up the window (the status line shows progress, and the playing patch
restarts to pick them up when loading is done). Samples are named after
the file (`samples/voice.wav` is `"voice"`); from the REPL use `(samples/load-wav! "name" "path.wav")`. Any
bit depth, rate and channel count works: files are mixed to mono and
resampled. A sample plays at its own pitch on C4. Patches keep the buffer
they started with, so reloading a sample takes effect on the next compile
or `(synth/reload!)`.

Processors (`:chain` or `:fx`):

| Node | Params |
|---|---|
| `:svf` | `:mode` low/high/band/notch/peak, `:cutoff`, `:res`, `:drive` |
| `:ladder` | `:mode` lp24/lp12/bp24/hp24, `:cutoff`, `:res`, `:drive` |
| `:adsr` | `:attack`, `:decay`, `:sustain`, `:release`; follows note on/off, scales by velocity. `:chain` only |
| `:overdrive` | `:drive` |
| `:fold` | wavefolder: `:gain`, `:offset` |
| `:crush` | bitcrusher: `:downsample`, `:crush` |
| `:delay` | `:time` (≤ 2 s), `:feedback`, `:mix` |
| `:chorus`, `:flanger` | `:rate`, `:depth`, `:delay`, `:feedback` |
| `:phaser` | `:rate`, `:depth`, `:freq`, `:feedback` |
| `:tremolo` | `:shape` sine/triangle/square, `:rate`, `:depth` |
| `:resonator` | modal body tuned to the note, rung by its input: `:structure` (0.25–0.3 harmonic, else bell-like), `:brightness`, `:damping`, `:level`. `:chain` only |
| `:karplus` | Karplus-Strong string tuned to the note, rung by its input: `:nonlinearity`, `:brightness`, `:damping`, `:level`. `:chain` only |
| `:mix` | `:of [id ...]` (1–4 inputs), levels `:a` `:b` `:c` `:d` (see parallel paths) |
| `:limiter` | `:gain`; must be last, runs on the sum |

**Parallel paths.** A `:chain` or `:fx` node normally processes the output
of the node before it. With `:from` it reads an earlier node of the same
section instead, or `:in`, the section's input (the voice's summed
sources, or for `:fx` the sum of the voices). A `:mix` node sums the nodes
in its `:of`:

```clojure
:chain [[:svf {:id :body :mode :low :cutoff 500}]
        [:svf {:id :air :mode :band :cutoff 2500 :from :in}]  ; parallel to :body
        [:crush {:from :air}]
        [:mix {:of [:body :crush] :b 0.5}]
        [:adsr {}]]
:fx    [[:delay {:mix 1}] [:mix {:of [:in :delay] :b 0.3}]]  ; dry + wet
```

In the editor, processors show an **input** row (prev, in, or an earlier
node) and mixers a **mix of** row of toggles. Removing a node drops the
reads of it. See the `split` preset.

Modulators (`:mod`):

| Node | Params |
|---|---|
| `:lfo` | `:to [node param]`, `:shape` sine/triangle/saw/square, `:rate`, `:amount` |
| `:env` | `:to [node param]`, `:attack`, `:decay`, `:sustain`, `:release`, `:amount`; follows the note gate |
| `:velocity` | `:to`, `:amount`; 0 to 1 with note velocity |
| `:wheel` | `:to`, `:amount`; the mod wheel, 0 to 1 |
| `:keytrack` | `:to`, `:amount`; 0 at C4, ±1 five octaves away (one octave = 0.2) |

```clojure
:mod [[:lfo {:to [:ladder :cutoff] :rate 3 :amount 0.35}]
      [:env {:to [:ladder :cutoff] :decay 0.25 :sustain 0 :amount 0.3}]]
```

`:amount` (−1 to 1) is the fraction of the target's range swept, on the
same log or linear scale as its slider, so 0.3 on a cutoff is the same
sweep at 200 Hz as at 2 kHz. The slider still sets the centre; modulators
on one param add up. A modulator runs where its target does: per voice
(each voice has its own LFO phase and envelope) or once on the sum for
`:fx` targets, so `:env` can't drive an `:fx` param. Modulated values
update every 32 samples (0.7 ms). The editor's **Add** puts modulators
in a Modulation section with buttons to pick the target.

Presets in `patches/`: `init`, `acid`, `supersaw`, `wind`, `pluck`,
`bells`, `drums`, `fold`, `wobble`, `grains`, `split`, `marimba` (noise
bursts through a resonator and a string in parallel).

Patches are checked before any C++ is generated. Errors are `ex-info` with
the `:path` of the bad node, e.g. `[:chain 0]`, and the allowed range or
values. Changing only numeric params writes atomics. Changing structure
compiles a new struct; code for a structure seen before is reused. The first
compile in a process parses the DaisySP headers (~1 s); later ones take
12–15 ms.

## Sequencer

`jank-synth.seq` plays patterns on the audio thread, timed by the sample
clock: steps start on their exact sample however busy jank or the GUI is.
A pattern is data:

```clojure
(require '[jank-synth.seq :as seq])
(synth/load-patch! (presets/load-preset "drums"))
(seq/play! {:bpm 124 :steps 16 :gate 0.3
            :tracks [{:voice 0 :notes "X...x...X...x..." :note 36}
                     {:voice 1 :notes [nil nil 60 nil nil nil [64 1.0] nil]}]})
(seq/stop!)
```

Up to 8 tracks and 64 steps. Each track plays one patch voice: while
playing, the sequencer writes that voice's note slots each block, so
patches need no changes to be sequenced. Calling `play!` again with an
edited pattern takes effect from the next step. `:swing` (0 to 0.75)
lengthens even steps and shortens odd ones by that fraction, so
off-beats land late; 1/3 gives a triplet shuffle. The editor has a
**Swing %** box. `:locks` sets live params per step (parameter locks,
up to 4 per step). Live params are shared by all voices, so a lock
affects the whole patch for that step, then the knob takes over again:

```clojure
:locks {12 {[:svf :cutoff] 4000} 14 {[:svf :cutoff] 4000 [:svf :res] 0.8}}
```

In the editor, the **Lock** row under the grid picks a node and param.
The small box under each step locks that step at the param's current
value, and the step's slider then sets the value. Locks on other params
are kept while you switch the lane, and Save stores them with the
pattern. See the `jank-synth.seq` docstring for every key.

Saving a preset from the editor also saves the grid, if any cell is on,
as a `:pattern` key in the file. Loading such a preset restores the grid
(`drums` has one). From code: `(presets/save-preset! name patch pattern)`
and `(presets/load-full name)` → `{:patch .. :pattern ..}`.
`load-preset` returns the patch alone.

## MIDI input

The editor opens an ALSA sequencer client called `jank-synth` and connects
every MIDI source it finds at startup; notes play through the same voice
allocator as the computer keyboard. Connect a device plugged in later with
`aconnect <device> jank-synth`. To map a controller to a slider, click
**learn** beside it, then move the knob: the button then shows its CC.
Clicking the button again removes the mapping. Mappings are saved to
`midi.edn` (not in presets, since they belong to your controller) and
loaded at startup. Or from the REPL:

```clojure
(require '[jank-synth.midi :as midi])
(midi/learn! :svf :cutoff 74)   ; CC 74 sweeps the filter, log-scaled
```

Pitch bend bends every voice, ±2 semitones by default
(`(swap! midi/config assoc :bend-range 12)` for an octave). The mod wheel
(CC 1) drives `:wheel` modulators. From code, use `(synth/bend! semitones)`
and `(synth/wheel! 0..1)`. CC 123 releases every note. Program change and
everything else reach handlers registered with `midi/on-event!`. Exported
plugins handle bend and the mod wheel the same way. Without `/dev/snd/seq` (some containers)
the editor runs without MIDI and says so in the status line.

## Export as a CLAP plugin

A patch can be exported as a CLAP instrument that runs without jank:

```sh
devenv shell -- ./run export-clap acid "Acid Bass"
cp target/export/acid/build/acid_bass.clap ~/.clap/
```

or from the REPL, `(export/clap! patch "target/export/mine" {:name "Mine"})`
then `(export/build! *1)`. The project in `target/export/<name>/` holds the
generated patch C++ (the same source the live engine compiles), a header
with its params, the fixed wrapper `native/clap/clap_plugin.cpp` and a
`CMakeLists.txt` that compiles DaisySP from `vendor/`. Live params become
automatable plugin params with the patch's values as defaults; static
params are baked in. Samples the patch reads are embedded. Notes come in as
CLAP or MIDI events, voices are allocated as in the editor, and the plugin
state saves param values.

The binaries are built to load in hosts with an older system than the
build machine: Flatpak Bitwig, other distros. The CLAP needs glibc 2.32 and
libstdc++ from GCC 11 or newer; the VST3 needs glibc 2.34
(`docs/gotchas.md`).

Exported plugins have no GUI of their own yet, so hosts show generic
param sliders. The options for adding one (a native knob and meter
window, Qt, or reusing the jank editor) are weighed in
[docs/vst-ui.md](docs/vst-ui.md).

A preset's step pattern (`:pattern`, with swing and parameter locks) is
exported too, or pass `:pattern` to `export/clap!`. The plugin plays the
pattern while the host transport runs: it uses the host tempo, starts at
the host's song position (a loop or a seek jumps to the matching step), and
stops with the transport. Keys played meanwhile take the remaining voices,
as they do in the editor. The plugin runs the live engine's own sequencer
(`native/jank_synth/sequencer.hpp`).

The export test builds plugins for several patches and renders the same
notes and automation through the plugin (with a small host,
`native/clap/clap_render.cpp`) and the live engine: they match to 1e-5,
including a pattern played from the host transport. If
[clap-validator](https://github.com/free-audio/clap-validator) is on `PATH`
(or `CLAP_VALIDATOR` is set), the test runs it on every exported plugin;
all of its applicable tests pass.

**VST3.** With checkouts of
[clap-wrapper](https://github.com/free-audio/clap-wrapper) and the
[VST3 SDK](https://github.com/steinbergmedia/vst3sdk) (tag
`v3.8.0_build_66`; MIT since 3.8; newer SDKs don't compile with
clap-wrapper yet), the export also builds a self-contained `.vst3`:

```sh
git clone https://github.com/free-audio/clap-wrapper ~/src/clap-wrapper
git clone --recurse-submodules --branch v3.8.0_build_66 https://github.com/steinbergmedia/vst3sdk ~/src/vst3sdk
devenv shell -- env CLAP_WRAPPER_ROOT=~/src/clap-wrapper VST3_SDK_ROOT=~/src/vst3sdk ./run export-clap pluck
cp -r target/export/pluck/build/Release/pluck.vst3 ~/.vst3/
```

Steinberg's validator passes all 47 of its tests on exported VST3s. This
isn't automated: the SDK is 250 MB. AU (macOS) isn't tried.

## The M0 spike

`./run spike` (or `./dev spike`) is the first prototype: one hand-written
C++ patch with a cutoff dial, resonance and pitch sliders, and a waveform
combo box that recompiles. Its namespace, `jank-synth.spike`, shows the
engine API without the patch compiler.

![spike UI](docs/spike.png)

## Other programs

All run as `devenv shell -- <command>` from the project directory.

| Command | What it does |
|---|---|
| `./run editor [preset]` | The patch editor (AOT build) |
| `./run spike` | The M0 spike UI |
| `./dev [name]` | JIT mode with nREPL; runs `jank-synth.dev-<name>`, default `editor` |
| `./run demo [seconds]` | Terminal-only: compiles a saw patch, plays a 4 s arpeggio, prints stats |
| `./run soak [seconds] [every]` | Xrun soak: plays for 180 s, recompiling every 5 s; exits 1 on any xrun |
| `./run recompile-bench [n]` | Memory and time per live recompile (n = 100) |
| `./run-tests` | Builds and runs all tests, headless (offscreen Qt, null audio driver) |
| `./build.sh <name>` | Force a build. `OPT=0..3` (default 2), `RUNTIME=dynamic\|static` (default dynamic) |

`./run <name>` builds `target/<name>` from `examples/jank_synth/` or
`test/jank_synth/` when sources are newer, then runs it. Add `--build-only`
to only build. Set `JSYNTH_DRIVER=portaudio|null|auto` (default `auto`) to
choose the audio driver for `editor`, `spike`, `demo` and `soak`.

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
patch data ── validate ── layout ──┬─ same structure ─► values ─► std::atomic<float>[256] ──┐
 (REPL, UI)                        │                                                         ▼
                                   └─ new structure ─► C++ source ─► cpp/raw ─► patch_vN ─► atomic swap + 10 ms crossfade
                                                                                            │
scope ◄── ring buffer ◄── PortAudio callback (C++ only) ◄───────────────────────────────────┘
```

- **`src/jank_synth/nodes.jank`**: the node catalogue. Each node is data:
  its DaisySP class, C++ templates for init, per-block param application and
  per-sample processing, and its params with kind (`:live` or `:static`),
  default and range.
- **`src/jank_synth/compile.jank`**: pure functions. `validate` checks a
  patch, `layout` assigns each live param a slot in the param array,
  `generate` fills the templates into one C++ struct with a nested
  `voice_t` (the voice and chain nodes) and an array of them, followed by
  the fx nodes. Slots 0–63 hold pitch, gate, velocity and a note counter for
  each of 16 voices. Live params alternate between two banks on each
  recompile, so the patch fading out keeps reading its own values.
- **`src/jank_synth/core.jank`**: `load-patch!`, `set!`, notes and voice
  allocation, undo/redo, and a cache of compiled structures.
- **`src/jank_synth/ui.jank`**: the editor. Node panels are a `cljn-qt.ui`
  view of the patch atom.
- **`src/jank_synth/presets.jank`**: EDN presets in `patches/`.

- **`native/jank_synth/engine.hpp`**: PortAudio, null and offline drivers;
  current/pending patch with crossfade; retired patches handed back through a
  lock-free queue and freed off the audio thread; scope ring buffer; stats.
- **`native/jank_synth/patch.hpp`**: what generated code includes: the
  `jsynth::patch` base (`init(sr)`, `process(params, out, n)`) and
  `register_type<T>(name)`. The registry itself lives in
  `target/libjanksynth.so`, so AOT binaries and code compiled at runtime
  share it.
- **`src/jank_synth/engine.jank`**: the low-level control API: `start!`,
  `stop!`, `compile-cpp!`, `load!`, `set-param!`, `scope`, `spectrum`, `stats`,
  `render!`.
- Every compile gets a fresh struct name (`spike_v12`), because C++ names
  can't be redefined. Old code stays loaded: ~50 KiB (JIT) to ~175 KiB (AOT)
  per recompile.

AOT binaries use jank's `--runtime dynamic`, which includes Clang/LLVM, so
the live compiles work there as in the REPL.
Measurements: [docs/findings.md](docs/findings.md).

## Using the engine directly

Below the patch compiler, the engine takes any C++ struct derived from
`jsynth::patch`:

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
examples/jank_synth/  editor, spike, demo, soak, recompile_bench, export_clap, dev_*
native/jank_synth/    engine.hpp, patch.hpp, registry.cpp, samples.cpp, midi.cpp
native/clap/          clap_plugin.cpp (exported plugin wrapper), clap_render.cpp (test host)
src/jank_synth/       engine, nodes, compile, core, presets, samples, seq, midi, export, ui
patches/              EDN presets
samples/              WAVs loaded at editor start (granular player)
test/jank_synth/      engine, spike, compile, presets, editor, edits, seq, midi, samples, export tests
docs/                 findings.md (measurements), gotchas.md (pitfalls),
                      vst-ui.md (plugin GUI options)
vendor/DaisySP        submodule
vendor/clap           submodule (CLAP headers, MIT)
scripts/env.sh        compiler flags; builds target/*.so
```

## License

DaisySP is MIT licensed (`vendor/DaisySP/LICENSE`), as are the CLAP headers
(`vendor/clap/LICENSE`). The LGPL parts of DaisySP
(`DaisySP-LGPL`) are deliberately not used.
