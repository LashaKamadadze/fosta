#!/usr/bin/env bash
# An up-to-date build: prints the path of the program.
#   fresh.sh        release build (build/qa/bin/fosta-N, the newest that linked)
#   fresh.sh san    with the address and undefined-behaviour sanitizers
# Compiles only what changed; when the tree does not build just now, you get the last
# good one and a word on stderr.
set -euo pipefail
cd "$(dirname "$0")/../.."
kind=${1:-qa}; B=build/$([ "$kind" = san ] && echo qa-san || echo qa)
mkdir -p "$B/bin"; exec 9>"$B/lock"; flock 9
if nix develop ~/.cache/fosta-dev -c make -s -j6 B="$B" $([ "$kind" = san ] && echo SAN=1) "$B/fosta" >"$B/make.log" 2>&1; then
    n=$(sha256sum "$B/fosta" | cut -c1-10); [ -e "$B/bin/fosta-$n" ] || cp "$B/fosta" "$B/bin/fosta-$n"
    ln -sfn "fosta-$n" "$B/bin/last"; ls -t "$B"/bin/fosta-* | tail -n +9 | xargs -r rm -f
else echo "the tree does not build just now: $(grep -m1 -E 'error|undefined' "$B/make.log")" >&2; fi
readlink -f "$B/bin/last"
