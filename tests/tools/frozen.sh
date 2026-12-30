#!/usr/bin/env bash
# A copy of the tree at one moment, and the program and the test driver built from it: nobody's save can fall into the middle of the build
# (an object with the old header and one with the new link together, and read each other wrongly: tests/tools/one_layout.py finds that).
#   frozen.sh NAME     makes /tmp/fosta-frozen-NAME; prints the driver and the program
set -euo pipefail
cd "$(dirname "$0")/../.."
c=/tmp/fosta-frozen-${1:?name}; mkdir -p "$c"
for _ in $(seq 20); do # until nothing was saved while it was copied
    for d in src tests packaging; do nix shell nixpkgs#rsync -c rsync -a --delete --exclude __pycache__ "$d/" "$c/$d/"; done; cp -p Makefile LICENSE NOTICE "$c/"
    diff -rq src "$c/src" >/dev/null && diff -rq -x __pycache__ tests "$c/tests" >/dev/null && break
    sleep 2
done
cd "$c"
nice nix develop ~/.cache/fosta-dev -c sh -c 'make -s -j4 -f tests/app/live.mk B=build/live-app/plain && make -s -j4 B=build/rel build/rel/fosta' >build.log 2>&1 || { grep -m3 -E 'error|undefined' build.log >&2; exit 1; }
echo "$c/build/live-app/plain/driver"; echo "$c/build/rel/fosta"
