#!/usr/bin/env bash
# What Fosta costs: builds the release in $B (build/perf), then
#   perf.sh                  start, memory and rest, then every scene of perf_frames.c
#   perf.sh start [RUNS]     only the first (sway and D-Bus of its own, without a screen)
#   perf.sh list beside letter scroll long compose pages big    only these scenes
# Look at the load it prints: times mean something below about 4; instructions always do.
set -euo pipefail
cd "$(dirname "$0")/../.."
B=${B:-build/perf}; R=$B/release
make -s -j4 B="$B" release
if [ $# -eq 0 ] || [ "$1" = start ]; then
    echo "load $(cut -d' ' -f1-3 /proc/loadavg)"
    nix shell nixpkgs#{sway,dbus,fontconfig,python3} -c python3 tests/tools/perf_start.py "$R/fosta" "${2:-9}"
    [ $# -eq 0 ] || exit 0
fi
objects=$(for f in src/*/*.c; do [ "$f" = src/app/main.c ] || { o=${f#src/}; echo "$R/obj/${o%.c}.o"; }; done)
# shellcheck disable=SC2086
gcc -std=gnu23 -O2 -g -Wall -Wextra -Wno-missing-field-initializers -Isrc -Wl,--wrap=dl_render -o "$B/perf_frames" tests/tools/perf_frames.c $objects -lm -lpthread
echo "load $(cut -d' ' -f1-3 /proc/loadavg)"
exec "$B/perf_frames" "$@"
