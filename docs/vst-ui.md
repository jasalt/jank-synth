# Plugin GUI for CLAP/VST3 exports: options and open questions

Exported plugins have no GUI yet. Hosts show their generic parameter
sliders. This note records what was checked (December 2026) before
choosing how to add one. Nothing here is implemented.

## Goal

A minimal window shows a knob per live param and output meters. Later it
could add the scope, spectrum and step grid.

## What already makes this easy

- **One GUI covers both formats.** clap-wrapper turns a CLAP GUI
  (`CLAP_EXT_GUI`) into a VST3 `IPlugView`. On Linux it also connects the
  host's run loop to the plugin's timers and file descriptors. The GUI only
  needs to be written for CLAP.
- **The knob layout can be generated.** `patch_info.hpp` already lists
  every param with its module, name, range, default and unit. The GUI can
  build itself from that list, so every exported patch gets one.
- **Meters don't touch the audio thread's rules.** The audio thread
  stores block peak and RMS in atomics, and the GUI reads them on a host
  timer (about 30 Hz). This is the same pattern as `shown[]`, the
  main-thread copy of param values.
- **Param changes from the GUI** go to the host as automation gestures
  (`CLAP_EVENT_PARAM_GESTURE_BEGIN/END` plus `PARAM_VALUE` on the output
  queue, requested via `clap_host_params.request_flush`).

## Option A: a small native C++ GUI (recommended)

Draw directly with Xlib: a knob grid grouped by module, drag to change,
double-click to reset, value readouts, and a peak/RMS meter.

- **License and size:** MIT. About 500 lines of C++ and no extra libraries,
  since libX11 is on every Linux desktop and in the Flatpak runtime.
- **Portability:** keeps the portability floors in
  [gotchas.md](gotchas.md) (glibc 2.32 for CLAP, 2.34 for VST3), so it
  should load in Flatpak Bitwig.
- **Later:** [pugl](https://github.com/lv2/pugl) (ISC license) could
  replace raw Xlib and add macOS and Windows windowing. Without it, the GUI
  is Linux only.
- **Testing:** the plugin window can be embedded in a test host under Xvfb
  (if available) to check that knobs move params, the meter follows the
  audio, and to save a screenshot. Embedding in Bitwig (XWayland on a
  Wayland desktop) has to be checked by hand.

## Option B: Qt GUI written in C++

This can't reuse the editor's jank code (see option C). It has the
following problems:

- **Bundling and glibc.** Hosts don't ship Qt, so the plugin would have to
  bundle about 33 MB (Core, Gui, Widgets) plus the xcb platform plugin. The
  Nix Qt (6.11) is built against glibc 2.42, so the plugin would stop
  loading in Flatpak Bitwig, just as the original TLS problem did. Getting
  around this means building Qt on an old system.
- **Event loop.** Qt expects to own the event loop through `QApplication`,
  but in a plugin the host owns it. Qt would have to run on its own thread
  with its own X11 connection, and its window would be placed inside the
  host's.
- **Version clashes.** Two plugins in one process that use different Qt
  versions can crash the host. Bitwig's per-plugin sandboxing reduces this
  risk, but most hosts don't sandbox.

If it's ever wanted, it should be an export option (off by default).

## Option C: reuse the jank editor UI in the plugin (prototype only)

### What can't come along

These parts recompile the patch at runtime. That requires jank's
dynamic runtime plus `libLLVM` (193 MB) and `libclang-cpp` (91 MB), and
the plugin's patch is fixed at export:

- adding, removing or moving nodes; the voice count
- static params (shape and mode buttons, sample choice)
- routing (`:from`, `:mix :of`) and modulator targets
- loading presets
- undo/redo of structural edits
- the generated C++ view

Other parts that don't fit a plugin:

- **MIDI input and MIDI learn** (`midi.jank`, ALSA): the host sends MIDI
  and handles controller mapping.
- **The engine status line** (driver, xruns, block times): it describes the
  PortAudio engine, which a plugin doesn't have.
- **Loading `samples/`:** samples are embedded at export.

### What could be reused, with an adapter

- **Live param sliders:** `param-row`, without the learn button.
- **Scope and spectrum:** `draw-scope` and `draw-spectrum` as they are. The
  plugin would need to fill the same output ring buffer.
- **Step grid, swing and lock lane:** the plugin runs the same
  `sequencer.hpp`, so these can edit its pattern directly.
- **Computer-keyboard notes:** these need a queue from the UI to the audio
  thread.

`ui.jank` calls `jank-synth.core`, `engine`, `compile` and `midi`
directly. Loading those namespaces pulls in PortAudio and the compiler.
The view code would have to be split from a small backend namespace
(`set!`, `get-param`, `scope`, `spectrum`, `seq-load!`, `note-on!`), with
one implementation for the editor and one for the plugin's atomics.

### Blockers to check first

1. **The AOT object code isn't PIC.** `target/_cache/.../jank_synth/ui.o`
   uses `R_X86_64_32` relocations in its function sections, so it can't be
   linked into a `.so` (`.clap`). `jank compile --output-target cpp`
   followed by our own `-fPIC` build might work; it hasn't been tried. The
   runtime archive `libjank-static-runtime.a` (29 MB) has no such
   relocations.
2. **The static runtime is untested with jank-qt.** The runtime without
   LLVM is the static one, but the editor uses the dynamic one. jank-qt's
   `cpp/raw` expands at compile time, which should work ahead of time, but
   nobody has checked.
3. **Event loop.** `qt/run!` takes over the calling thread. `qt/start!`
   runs Qt on its own thread (Linux REPL mode), which fits a plugin,
   combined with reparenting into the host's X11 window.
4. **One jank runtime per process.** The runtime and its GC are process
   singletons. Two exported jank plugins in one host process would need
   all of their symbols hidden, and might still clash.
5. **glibc.** As with option B, Nix-built jank and Qt need glibc 2.42, so
   a prototype only loads in a non-Flatpak host on the build machine
   (Reaper, native Bitwig) or in the test host.

The binary would be large: the runtime archive (29 MB before linking)
plus Qt (about 33 MB).

**Suggested first step if pursued:** a jank-qt window with one slider and
the scope, built into a `.clap` with `-fPIC`, opened by a test host under
Xvfb. Only if that works, start the `ui.jank` split.

## Open questions

- **Meters:** output only, or also per-voice activity and the current
  sequencer step?
- **Qt:** acceptable as an optional, non-portable export setting, or
  native only?
