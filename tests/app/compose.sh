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
cp "$here/../data/photo/film.mp4" "$tmp/walk.mp4"
{ printf '<p>From a page</p><p><img src="data:image/jpeg;base64,'; base64 -w0 "$tmp/walk.jpg"; printf '"></p>'; } >"$tmp/pasted.html"
{ printf 'From: Lia Example <lia@far.example>\r\nTo: mariam@kobalia.example\r\nSubject: Two pictures\r\nDate: %s\r\nMessage-ID: <two@far.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nHere they are.\r\n' "$(LC_ALL=C date -R)"
  for n in walk plain; do printf -- '--b\r\nContent-Type: image/jpeg; name=%s.jpg\r\nContent-Disposition: attachment; filename=%s.jpg\r\nContent-Transfer-Encoding: base64\r\n\r\n' $n $n; base64 "$tmp/$n.jpg"; done
  printf -- '--b\r\nContent-Type: application/octet-stream; name=scan.jxl\r\nContent-Disposition: attachment; filename=scan.jxl\r\nContent-Transfer-Encoding: base64\r\n\r\n'; base64 "$here/../data/photo/still.jxl"; printf -- '--b--\r\n'; } | sed 's/walk\.jpg/came.jpg/g' >"$tmp/came.eml"
# Pictures of other kinds in formatted text: two in base64, one written in capitals, one with percent signs
{ printf '<p>Kinds</p>'; for n in still.avif page.tif; do printf '<p><img src="data:image/%s;base64,' "$(case $n in *.tif) echo tiff ;; *) echo avif ;; esac)"; base64 -w0 "$here/../data/photo/$n"; printf '"></p>'; done
  printf '<p><img src="DATA:IMAGE/JPEG;BASE64,'; base64 -w0 "$tmp/walk.jpg"; printf '"></p><p><img src="data:image/jpeg,'; od -An -v -tx1 "$tmp/walk.jpg" | tr -d '\n' | sed 's/ /%/g'; printf '"></p>'; } >"$tmp/kinds.html"
{ printf 'From: Lia Example <lia@far.example>\r\nTo: mariam@kobalia.example\r\nSubject: A scan\r\nDate: %s\r\nMessage-ID: <scan@far.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nHere it is.\r\n--b\r\nContent-Type: application/octet-stream; name=scan.bin\r\nContent-Disposition: attachment; filename=scan.bin\r\nContent-Transfer-Encoding: base64\r\n\r\n' "$(LC_ALL=C date -R)"; base64 "$tmp/walk.jpg"; printf -- '--b--\r\n'; } >"$tmp/bin.eml"
head -c 400 "$here/../data/photo/part.png" >"$tmp/cut.png"
. "$here/../tools/how.sh"
bad=0
for s in "$here"/compose/${ONLY:-*}.txt; do
    sed "s#TMP/#$tmp/#" "$s" >"$tmp/$(basename "$s")"
    for scale in 1 2; do
        if out=$(timeout 120 "$program" --demo --headless "$tmp/$(basename "$s")" --size 1280x800 --scale $scale 2>&1); then echo "ok      compose/$(basename "$s" .txt) at scale $scale"
        else code=$?; bad=1; echo "FAILED  compose/$(basename "$s" .txt) at scale $scale"; how $code; echo "$out" | tail -15 | sed 's/^/        /'; fi
    done
done
# What went out: of each letter so many pictures, and nothing in them but what shows them. What was put back is byte for byte the file that was attached
sent() { if python3 -I "$here/compose/places_gone.py" "$tmp" "$@"; then echo "ok      nothing but the pictures in $*"; else bad=1; echo "FAILED  nothing but the pictures in $*"; fi; }
case ${ONLY:-photos} in photos) sent without:2 pasted:1 passed:3 with=walk.jpg ;; esac
case ${ONLY:-photos_more} in photos_more) sent beside:2 kinds:4 bin_out:1 ;; esac
[ $bad = 0 ]
