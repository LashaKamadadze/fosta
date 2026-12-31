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
cp "$here/../data/photo/little.jpg" "$tmp/walk.jpg"; cp "$here/../data/photo/nowhere.jpg" "$tmp/plain.jpg"; echo "-----BEGIN PGP SIGNATURE-----" >"$tmp/walk.jpg.asc"
. "$here/../tools/how.sh"
bad=0
for s in "$here"/compose/*.txt; do
    sed "s#TMP/#$tmp/#" "$s" >"$tmp/$(basename "$s")"
    for scale in 1 2; do
        if out=$(timeout 120 "$program" --demo --headless "$tmp/$(basename "$s")" --size 1280x800 --scale $scale 2>&1); then echo "ok      compose/$(basename "$s" .txt) at scale $scale"
        else code=$?; bad=1; echo "FAILED  compose/$(basename "$s" .txt) at scale $scale"; how $code; echo "$out" | tail -15 | sed 's/^/        /'; fi
    done
done
# What went out of photos.txt: the same picture without the place, and with it only where it was put back
photo() { sed -n '/walk.jpg/,/^--/p' "$tmp/$1.eml" | tr -d '\r' | grep -E '^[A-Za-z0-9+/=]{40,}$|^[A-Za-z0-9+/]+=*$' | base64 -d 2>/dev/null >"$tmp/$1.jpg"; }
photo without; photo with
if cmp -s "$tmp/with.jpg" "$tmp/walk.jpg" && grep -aq GPSLatitude "$tmp/with.jpg" && ! grep -aq GPSLatitude "$tmp/without.jpg" && grep -aq Testcam "$tmp/without.jpg" &&
    [ "$(stat -c %s "$tmp/without.jpg")" = "$(stat -c %s "$tmp/walk.jpg")" ]; then echo "ok      the place in what was sent"
else bad=1; echo "FAILED  the place in what was sent"; fi
[ $bad = 0 ]
