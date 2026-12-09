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
