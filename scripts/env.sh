# Sourced by dev, build.sh, run-tests. Sets JANK and jank_flags.
# Run inside `devenv shell` (see devenv.nix): jank, Qt, PortAudio and the
# DaisySP library then share one glibc and the JIT loads them directly.
if [[ -z ${JQT_NIX_ENV:-} ]]; then
  echo "jank-synth: run inside 'devenv shell' (or 'devenv shell -- ./dev ...')" >&2
  exit 1
fi
JANK=${JANK:-jank}
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
qt_src=${CLJN_QT_SRC:-$root/../cljn-qt/src}

# target/libdaisysp.so: DaisySP's own CMake builds a static library; the JIT
# needs a shared one. Rebuilt when any DaisySP source is newer.
daisy=$root/vendor/DaisySP/Source
daisy_incs=(-I "$daisy")
for d in "$daisy"/*/; do daisy_incs+=(-I "${d%/}"); done
lib=$root/target/libdaisysp.so
if [[ ! -f $lib || -n $(find "$daisy" -newer "$lib" -name '*.cpp' -o -newer "$lib" -name '*.h' | head -1) ]]; then
  [[ -f $daisy/daisysp.h ]] || { echo "jank-synth: run 'git submodule update --init vendor/DaisySP'" >&2; exit 1; }
  mkdir -p "$root/target"
  echo "building $lib" >&2
  ${CXX:-clang++} -std=c++17 -O2 -fPIC -shared -w "${daisy_incs[@]}" \
    $(find "$daisy" -name '*.cpp') -o "$lib"
fi

# target/libjanksynth.so: the patch registry, shared by the AOT binary and
# patches its runtime JIT compiles (native/jank_synth/registry.cpp).
synth_lib=$root/target/libjanksynth.so
synth_srcs=("$root"/native/jank_synth/*.cpp)
if [[ ! -f $synth_lib || -n $(find "$root/native" -newer "$synth_lib" \( -name '*.cpp' -o -name '*.hpp' \) | head -1) ]]; then
  echo "building $synth_lib" >&2
  ${CXX:-clang++} -std=c++17 -O2 -fPIC -shared -I "$root/native" "${daisy_incs[@]}" \
    "${synth_srcs[@]}" $(pkg-config --cflags --libs alsa) -o "$synth_lib"
fi

# Keep Qt macros out of native identifiers and generated closure members.
jank_flags=(-D QT_NO_KEYWORDS)
for f in $(pkg-config --cflags --libs Qt6Widgets portaudio-2.0 alsa); do
  case $f in
    -I*|-D*|-L*) jank_flags+=("${f:0:2}" "${f:2}") ;;
    -l*) jank_flags+=("$f") ;;
  esac
done
jank_flags+=("${daisy_incs[@]}" -L "$root/target" -ldaisysp -ljanksynth
             -I "$root/src" -I "$root/native" -I "$qt_src")
module_path=src:examples:test:$qt_src
