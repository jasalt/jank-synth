# Gotchas

Problems hit while building jank-synth, with what to do instead. cljn-qt's
[clojurenative-gotchas.md](../../cljn-qt/docs/clojurenative-gotchas.md) covers more general
jank behaviour (`catch :default`, `format`, `cpp/new`, …). Measurements and
background are in [findings.md](findings.md).

Checked with jank `/nix/store/hm5i5irvlvxb81n32wfzn53k9n6hhgfh-jank-git`
(2026-12). Re-check when upgrading.

## Live C++ compiles in AOT binaries

### The static runtime has no `eval`

```
error: The 'eval' feature is unsupported in a static runtime.
```

`jank compile` defaults to `--runtime static`, so `(eval (list 'cpp/raw src))`
fails in the binary. **Do:** `build.sh` passes `--runtime dynamic`, which
links `libLLVM` and `libclang-cpp`. `RUNTIME=static ./build.sh x` is only
for programs that never compile at runtime.

### The binary's JIT gets no `-I` flags

Generated code that includes a project header fails with
`'jank_synth/patch.hpp' file not found` (or later, `daisysp.h`). The build's
`-I` flags don't carry over to the binary's built-in compiler. **Do:** `run`
exports `CPATH=native:vendor/DaisySP/Source`. Set it yourself if you run a
binary directly.

### `inline` globals get a second copy in the runtime JIT

With the patch registry `inline` in a header, the AOT binary and code
compiled at runtime each had their own copy. Patches registered fine and were
then not found: `jank-synth: unknown patch sine_v1`. In `./dev` (JIT only)
the same code worked.

**Do:** state that generated code shares with the engine lives in a shared
library: `native/jank_synth/registry.cpp` → `target/libjanksynth.so`,
declared (not defined) in `patch.hpp`. State only the engine touches can stay
`inline` in `engine.hpp`.

### Generated code includes `patch.hpp`, not `engine.hpp`

`engine.hpp` pulls in `portaudio.h`, which isn't on `CPATH`.
`e/compile-cpp!` prepends `#include "jank_synth/patch.hpp"`. Generated
code registers with `jsynth::register_type<T>("T")`: `register_patch` takes a
plain function pointer, and a lambda returning `T*` doesn't convert to it.

## C++ inside jank

### Keep Qt keyword macros disabled in JIT and AOT builds

`scripts/env.sh` passes `-D QT_NO_KEYWORDS` to both `./dev` and `./build.sh`,
matching cljn-qt. Keep the two arguments separate in custom jank commands.
Use `Q_SIGNALS:`, `public Q_SLOTS:` and `Q_EMIT` in raw C++ rather than
`signals:`, `public slots:` and `emit`. Restart an existing REPL to pick up
compiler flags; reloading a namespace cannot change already included headers.

A member named `slots` in `engine.hpp` compiled in AOT but failed in
`./dev spike`, where cljn-qt's Qt headers were included first:

```
engine.hpp:33:17: error: structured binding declaration not permitted in this context
    patch *slots[size]{};
```

Without the flag, Qt defines `signals`, `slots` and `emit` as macros.
This also affects **jank locals**: jank turns closure captures into C++
struct members, so
`(let [{:keys [slots]} lo] (map (fn [n] … slots …) …))` in `compile.jank`
worked in the patch-compiler test but failed in the editor test with
`ISO C++11 does not allow access declarations` on
`struct …_ctx{jank::runtime::object_ref slots;`. `spike-test` now captures
all three names after loading Qt headers to catch regressions.

### DaisySP objects need value initialisation

Several DaisySP classes have `Foo() {}` constructors and an `Init()` that
doesn't set every member. `new T` leaves those as garbage; `new T()` on a
struct without a user-declared constructor zeroes it first. Generated
patches are created with `new T()` (`patch.hpp`).

### A namespace using `cljn-qt.native/with` must include its header

`(n/with [c QComboBox id] …)` expands to `cpp/jqt.as.…` calls. Without
`"cljn_qt/native.hpp"` in the *calling* ns's `:include`, analysis fails with
``Unable to find `jqt` within the global namespace``.

### Nullable C strings

`(cpp/getenv "X")` returns a `char*` that may be null. Check before
converting:

```clojure
(let [d (cpp/getenv "JSYNTH_DRIVER")]
  (if (cpp/== d cpp/nullptr) :auto (keyword (str (cpp/std.string d)))))
```

## jank vs Clojure

### `/` on integers truncates

```clojure
(/ 3 4)          ;; jank: 0     Clojure: 3/4
(/ (double 3) 4) ;; 0.75
```

The scope computed x as `(* w (/ i (dec n)))`, so every point had x = 0 and
the trace drew as a flat line. The test counted trace pixels and still
passed. **Do:** make one operand a double. Test drawings for their *shape*
(spike-test checks how many rows the trace spans), not just that pixels
exist.

### No `Math/…`

`Math/pow` is ``The symbol `Math/pow` could not be resolved``. Use
`(cpp/std.pow 300.0 (cpp/cast cpp/double x))` with `"cmath"` in the ns
`:include`.

### `slurp` of `/proc` files returns `""`

`/proc/self/statm` reports size 0, so `(slurp "/proc/self/statm")` is empty
and parsing it gives `nil`. Read such files in C++ (see
`examples/jank_synth/recompile_bench.jank`).

### cljn-qt handler arity

`:clicked` (and other signals whose default overload has no arguments) calls
the handler with zero args. `(fn [_] …)` throws `Invalid call … with 0 args`,
reported by cljn-qt as a handler error, not a crash. Use `(fn [] …)`.
`:value-changed`, `:toggled` and `:current-text-changed` pass one.

### No `clojure.edn`, no `file-seq`

`read-string` reads EDN-like data. On bad input it throws `jank.error_ref`,
which has no message; catch it and say "not valid EDN" yourself. `file-seq`
throws `TODO: port file-seq`; list directories with `std::filesystem` in a
`cpp/raw` block (`presets.jank`).

### Closure predicates with only `%1`

`#(str/includes? %1 "x")` is a one-argument fn. Calling it with two args is an
arity error, as in Clojure. Use `(fn [m _] …)` when a callback gets more
arguments than it uses.

### Catch all three exception kinds in test step runners

A `qt/later!` callback that catches only `jank.runtime.object_ref` lets
`std::exception` and `jank.error_ref` escape. cljn-qt logs `job threw: …`
and drops the job, so a chained test never reaches `qt/stop!` and hangs
until `timeout` kills it, with no failure line. Catch
`cpp/jank.runtime.object_ref`, `cpp/std.exception` and
`cpp/jank.error_ref`.

### `flush` isn't ported

`(flush)` throws `TODO: port flesh`. For unbuffered output from a test, run
it under `stdbuf -oL`.

## Running things

### Program arguments to `run-main` need `--`

```sh
$JANK … run-main jank-synth.recompile-bench 100     # Error: Extra positional args: 100
$JANK … run-main jank-synth.recompile-bench -- 100  # ok
```

`./run name args…` passes them straight to the binary; no `--` needed there.

### Piped input to the terminal REPL is read line by line

Piping a file into `jank … repl` fails on any form that spans lines
(`Unterminated list`, `Unterminated string`). Use an nREPL client, or put the
forms in a file and run it with `jank … run file.jank`.

### Don't trust exit status alone

jank AOT binaries can exit 0 after an uncaught exception, and a stray `)` at
the end of a test file printed `Unexpected closing character` while the
build carried on and the test still ran. `run-tests` therefore requires each
test's success line. Read the build output, not just the result.

## Environment

### Libraries must be built with the devenv's compiler

A `libdaisysp.so` built by the host's gcc (glibc 2.44) fails to load into Nix
jank (glibc 2.42): `GLIBC_2.43 not found`. `scripts/env.sh` builds both
`target/*.so` with the shell's `clang++`. Run everything inside
`devenv shell`.

### PortAudio from Nix can't find the host's PipeWire

On Fedora, ALSA's default device goes through PipeWire. Nix's alsa-lib looks
for the plugin in its own store path:

```
Cannot open shared library libasound_module_pcm_pipewire.so
```

PortAudio then finds no device, and `:auto` silently falls back to the
`:null` driver (no sound). `devenv.nix` sets `ALSA_PLUGIN_DIR` to Nix
PipeWire's plugin directory. Without a running PipeWire server (SSH, VMs) it
fails with `Unanticipated host error` instead. Check the `driver:` line the
demos print.

### AOT builds leak ~70 MB per build into TMPDIR

`jank compile` leaves `jank-main-*.o` (about 70 MB) and `jank-compile-*`
directories in `$TMPDIR`. On a tmpfs `/tmp` a few `./run-tests` runs fill it
and builds die with "Disk quota exceeded". `build.sh` points `TMPDIR` at
`target/tmp` and removes it when done.

### `case` with a literal `nil` branch can crash at runtime

```clojure
(defn h [kind a] (case kind :on (inc a) :off nil nil))
(h :on 1) ; error: An object of type `nil` was expected here, but a
          ; `small_integer` was provided instead.
```

jank seems to infer the `case` result type from the `nil` branch. Avoid
literal `nil` branches next to value-returning ones (use `(do nil)`-free
designs: return the same kind of value from every branch, or use `cond`).

### cljn-qt.ui reads a vector of nodes as one node

A view fn returning `[[:QWidget ...] [:QWidget ...]]` to splice two rows
fails with "node must be [:Class props? & children]". Return a seq (`list`,
`for`) instead; only seqs are spliced into the parent's children.

### A local called `name` shadows `clojure.core/name`

`compile/generate` takes the struct name as `name`; a later `(name k)`
inside it called the string ("Invalid call to `persistent_string` with
`1` args"). Use `clojure.core/name` there.

### jank regexes are ECMAScript (std::regex)

No inline flags: `#"(?i:wav)"` is a parse error ("Invalid '(?...)'
zero-width assertion"). Spell case-insensitivity out (`[wW][aA][vV]`).

### A test run in JIT can hide a missing require

`samples.jank` called a C++ helper defined by a `cpp/raw` in
`presets.jank`. In the JIT test run presets was already loaded, so it
worked; the AOT build of another test failed ("Unable to find `presets`
within namespace `jsynth`"). Run `./run-tests` (AOT) before committing,
and keep C++ helpers that several namespaces use in `native/`.

### Exported CLAP plugins: reuse of build directories

`cmake --build` in an export dir whose `CMakeLists.txt` names a different
target builds that target, not the one you expect (the export test once
wrote into the same dir as `./run export-clap`). The test now exports
into `target/export/test-<label>`.

### Don't name a local `var`

`(let [var (fn [id] ...)] (var x))` calls the `var` special form, not
the local: "This `ns/x` cannot be resolved as a var". The same goes for
other special forms (`fn`, `do`, `if`, `let`, `quote`, `throw`, `new`).

## AOT needs every header a test touches

A test calling `cpp/jsynth.run_command` passed under JIT, because another
namespace had already included `jank_synth/patch.hpp`, but failed the
AOT build with "Unable to find `run_command` within namespace `jsynth`".
Each namespace must `(:include ...)` the headers of the C++ it calls.

## Exported plugins must load with an older glibc than the build's

The devenv toolchain (GCC 15, glibc 2.42) produced plugins that Bitwig's
Flatpak refused to load: "version `GLIBC_ABI_GNU2_TLS' not found". The
Flatpak runtime's glibc is older than the build machine's. Three things
tied the binary to the build machine:

- **TLS dialect.** GCC 15 defaults to `-mtls-dialect=gnu2`, and with that
  any `thread_local` (`samples.cpp` has two) requires `GLIBC_ABI_GNU2_TLS`
  from glibc 2.42. The exported CMakeLists sets
  `add_compile_options(-mtls-dialect=gnu)` for every target, the wrapper
  included.
- **C23 scanf.** With glibc 2.38+ headers, `sscanf`/`strtol` bind to
  `__isoc23_*`. The plugin's state parsing now uses `strtod`, and
  `native/clap/glibc_compat.cpp` defines hidden `__isoc23_*` shims for the
  VST3 SDK's calls.
- **RUNPATH.** Nix's linker records `/nix/store` paths. They're removed
  after the build with `patchelf --remove-rpath`; hosts supply libstdc++.
  Static libstdc++ was tried and rejected because it pulls in the newest
  glibc symbols (stat, arc4random, ...).

Resulting floors: CLAP needs glibc 2.32 and GLIBCXX 3.4.29 (GCC 11). VST3
needs glibc 2.34. `export_test` checks the CLAP for GNU2_TLS, RUNPATH and
glibc ≤ 2.34. Because there's no RUNPATH, clap-validator runs with
`LD_LIBRARY_PATH` pointing at the toolchain's libstdc++.
