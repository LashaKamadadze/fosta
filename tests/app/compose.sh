#!/bin/sh
# Writing letters in the whole program, without a screen: tests/app/compose.sh [program]
here=$(cd "$(dirname "$0")" && pwd)
program=$(realpath "${1:-$here/../../build/fosta}")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export XDG_RUNTIME_DIR="$tmp" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent/bus
unset WAYLAND_DISPLAY DISPLAY
echo "Some notes" >"$tmp/notes.txt"
truncate -s 112M "$tmp/poster.pdf"
# 2 x 2 pixels
printf '%s' iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEElEQVR4nGM4YRMFRAwQCgAoDgV5D3pylwAAAABJRU5ErkJggg== | base64 -d >"$tmp/picture.png"
. "$here/../tools/how.sh"
bad=0
for s in "$here"/compose/*.txt; do
    sed "s#TMP/#$tmp/#" "$s" >"$tmp/$(basename "$s")"
    for scale in 1 2; do
        if out=$(timeout 120 "$program" --demo --headless "$tmp/$(basename "$s")" --size 1280x800 --scale $scale 2>&1); then echo "ok      compose/$(basename "$s" .txt) at scale $scale"
        else code=$?; bad=1; echo "FAILED  compose/$(basename "$s" .txt) at scale $scale"; how $code; echo "$out" | tail -15 | sed 's/^/        /'; fi
    done
done
[ $bad = 0 ]
