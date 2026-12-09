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
it (jank-qt gotcha). Generated code registers itself (a static initialiser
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
