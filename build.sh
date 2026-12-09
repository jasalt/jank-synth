#!/usr/bin/env bash
# AOT compile examples/jank_synth/<name>.jank or test/jank_synth/<name>.jank.
set -euo pipefail
cd "$(dirname "$0")"
name=${1:?usage: ./build.sh <example>}
OPT=${OPT:-2}
source scripts/env.sh
if [[ -d target/_cache && -n $(find src native -name '*.hpp' -newer target/_cache) ]]; then
  rm -rf target/_cache
fi
"$JANK" -O"$OPT" "${jank_flags[@]}" --module-path "$module_path" \
  compile "jank-synth.$name" --name "$name"
echo "built target/$name"
