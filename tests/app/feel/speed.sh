#!/usr/bin/env bash
# How long one waits (speed.c), for one version or two in turn, so that a busy moment meets both:
#   speed.sh ROUNDS TREE:OBJECTS [TREE:OBJECTS]     TREE has src/, OBJECTS the .o files of a build of it, as tests/tools/frozen.sh makes them:
#   SCENES="long mega" speed.sh 3 /tmp/fosta-frozen-a:build/rel /tmp/fosta-frozen-b:build/rel
# Times mean something below a load of about 16 (it is printed); above it only what is the same in all rounds.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); rounds=$1; shift
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
echo "wait 1" >"$t/script.txt"
i=0
for v in "$@"; do
    i=$((i + 1)); cd "${v%%:*}"
    gcc -std=gnu23 -O2 -g -Wall -Wextra -Wno-missing-field-initializers -Isrc -Wl,--wrap=win_present,--wrap=ui_begin -o "$t/speed$i" "$here/speed.c" \
        $(find "${v#*:}" -name '*.o' -not -path '*/obj/*' -not -name script.o) -lm -lpthread
done
for _ in $(seq "$rounds"); do
    i=0
    for v in "$@"; do i=$((i + 1)); echo "== $v, load $(cut -d' ' -f1 /proc/loadavg)"; env -u WAYLAND_DISPLAY "$t/speed$i" --demo --size 1536x960 --scale 2 --headless "$t/script.txt"; done
done
