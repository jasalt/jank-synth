#!/usr/bin/env bash
# AOT compile examples/jank_synth/<name>.jank or test/jank_synth/<name>.jank.
set -euo pipefail
cd "$(dirname "$0")"
name=${1:?usage: ./build.sh <example>}
OPT=${OPT:-2}
# dynamic: links Clang/LLVM so eval/cpp/raw (live patch compiles) work in
# the binary. The static runtime fails with "'eval' feature is unsupported".
RUNTIME=${RUNTIME:-dynamic}
source scripts/env.sh
if [[ -d target/_cache && -n $(find src native -name '*.hpp' -newer target/_cache) ]]; then
  rm -rf target/_cache
fi
# jank leaves its ~70 MB link object (jank-main-*.o) and jank-compile-*
# dirs in TMPDIR; on a tmpfs /tmp a few test runs fill it. Use a private
# temp dir and clear it after.
export TMPDIR=$PWD/target/tmp
rm -rf "$TMPDIR"; mkdir -p "$TMPDIR"
trap 'rm -rf "$TMPDIR"' EXIT
"$JANK" -O"$OPT" --runtime "$RUNTIME" "${jank_flags[@]}" --module-path "$module_path" \
  compile "jank-synth.$name" --name "$name"
echo "built target/$name"
