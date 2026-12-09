# jank-synth

A live-programmable synthesizer in [jank](https://jank-lang.org). Patches are
jank data, turned into C++ that wires [DaisySP](https://github.com/electro-smith/DaisySP)
blocks, compiled in-process with `cpp/raw` and swapped into the running audio
callback. See [PLAN.md](PLAN.md), [TODO.md](TODO.md) and
[docs/findings.md](docs/findings.md).

Status: M0. The engine runs, and so do runtime patch compiles. There is no
patch compiler, UI or example program yet.

## Setup

```sh
git submodule update --init vendor/DaisySP
devenv shell
```

All commands below run inside `devenv shell` (or `devenv shell -- <cmd>`).
The shell provides jank (from `../jank`), Qt, PortAudio and clang, all on
one glibc. The scripts refuse to run outside it. jank-qt is expected in
`../jank-qt` (override with `JANK_QT_SRC`).

The first run of any script builds two libraries in `target/`:

- `libdaisysp.so`: DaisySP as a shared library, for the JIT.
- `libjanksynth.so`: the patch registry from `native/jank_synth/registry.cpp`.

Each one is rebuilt when its sources change. The first jank run also builds
a precompiled header, which takes a while.

## Running

| Command | What it does |
|---|---|
| `./run-tests` | AOT-builds and runs every test, checking each one's success line |
| `./run <name>` | Runs `target/<name>`, an AOT build of `jank-synth.<name>` from `examples/` or `test/`. Rebuilds first when sources changed |
| `./run <name> --build-only` | Only builds it |
| `./build.sh <name>` | Always builds. `OPT=0..3` (default 2), `RUNTIME=dynamic\|static` (default dynamic) |
| `./dev [name]` | JIT mode with nREPL: runs `jank-synth.dev-<name>` (default `dev-synth`). No dev entry points exist yet |

For example:

```sh
./run-tests          # => engine render, swap and null driver passed
./run engine-test
```

AOT binaries are built with `--runtime dynamic`, so live patch compiles work
in them too. `./run` sets `CPATH` to `native/` and the DaisySP sources,
because the binary's built-in compiler doesn't get the build's `-I` flags.
To run a binary without `./run`, set that `CPATH` yourself. Details are in
[docs/findings.md](docs/findings.md#m02-engine-and-runtime-compiles-in-aot-binaries).

## REPL

Until there's a `dev-*` entry point, start a terminal REPL (which also starts
an nREPL server) with the project flags:

```sh
devenv shell -- bash -c 'source scripts/env.sh;
  exec "$JANK" "${jank_flags[@]}" --module-path "$module_path" repl'
```

Connect an editor to the nREPL port it prints, and evaluate forms from there.
The terminal prompt reads input line by line, so piping multi-line forms into
it fails with `Unterminated list`. Paste single lines, or save the forms to a
file and run that file with `"$JANK" … run file.jank` (same flags).

Compile a patch, load it and change it while it plays:

```clojure
(require '[jank-synth.engine :as e])

(e/start!)                 ; PortAudio, falling back to the :null driver
(e/set-param! 0 220)       ; param 0: frequency
(e/set-param! 1 0.3)       ; param 1: level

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
(e/load! p)                ; crossfades in at the next block

(e/set-param! 0 330)       ; parameter change: no recompile
(e/stats)                  ; driver, blocks, xruns, swaps, block times
(e/scope 256)              ; latest output samples
(e/stop!)
```

While stopped, `(e/render! 48000)` renders on the calling thread and returns
`{:peak … :rms … :finite? …}`.

## No sound card

`(e/start! {:driver :null})` renders on a C++ thread at real-time pace and
discards the output. Xrun counts and block timings still work, and the tests
use it. On a machine without audio, PortAudio prints ALSA/JACK probe errors
on stderr before `:auto` falls back to `:null`. They're harmless.

## Layout

```
native/jank_synth/   engine.hpp (drivers, swap, scope), patch.hpp (what
                     generated code includes), registry.cpp
src/jank_synth/      engine.jank (control API)
test/jank_synth/     engine_test.jank
vendor/DaisySP       submodule (MIT)
scripts/env.sh       flags, builds target/*.so; sourced by the scripts
```
