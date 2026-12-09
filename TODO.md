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

## M1–M4

See PLAN.md milestones; items are added here as they start.
