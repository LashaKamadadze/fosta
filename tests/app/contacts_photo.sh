#!/usr/bin/env bash
# Photos for a contact: a very large one, no picture at all, and one that comes too late: tests/app/contacts_photo.sh PROGRAM
set -uo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
dir=$(mktemp -d /tmp/fosta-photo-XXXXXX); trap 'rm -rf "$dir"' EXIT
python3 -I - "$dir/big.png" <<'P' || exit 1
import struct, sys, zlib
w, h = 6000, 6000
rows = [b"\0" + bytes(((x * 7 + k * 31) ^ (x >> 5)) & 255 for x in range(w * 3)) for k in range(8)]
c = zlib.compressobj(1); data = b"".join(c.compress(rows[y % 8]) for y in range(h)) + c.flush()
part = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
open(sys.argv[1], "wb").write(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + part(b"IDAT", data) + part(b"IEND", b""))
P
echo "this is no picture" >"$dir/none.png"
. "$(dirname "$0")/../tools/how.sh"
bad=0
try() { # NAME, the script on standard input
    { echo "size 1280 800 1"; echo "cmd go-contacts"; echo "wait 300"; echo 'dclick "Nino Beridze" listitem'; echo "wait 300"; cat; } >"$dir/$1.txt"
    if out=$(FOSTA_PATIENCE=20 timeout 180 "$program" --demo --headless "$dir/$1.txt" 2>&1); then echo "ok      $1"; else code=$?; bad=1; echo "FAILED  $1"; how $code; tail -8 <<<"$out"; fi
}
# The window does not wait for it: right after the drop there is no crop dialog yet
try large <<X
drop "Choose a photo" $dir/big.png
absent "Fit the photo into the stamp" heading
expect "Fit the photo into the stamp" heading
click "Use this photo" button
wait 300
click "Save" button
wait 300
check undo Changed Nino Beridze
X
try none <<X
drop "Choose a photo" $dir/none.png
expect "This picture could not be read."
expect "Save" button
X
# It does not come into the editor of another contact
try late <<X
drop "Choose a photo" $dir/big.png
key esc
wait 100
cmd new-contact
wait 3000
never "Fit the photo into the stamp" heading
expect "Add contact" button
X
# Save before it has been read waits for it (424), and the editor stays when the photo is not wanted after all
try saved <<X
drop "Choose a photo" $dir/big.png
click "Save" button
expect "The photo is still being read." status
expect "Fit the photo into the stamp" heading
click "Use this photo" button
wait 400
absent "Choose a photo" button
check undo Changed Nino Beridze
X
try saved_not <<X
drop "Choose a photo" $dir/big.png
click "Save" button
expect "Fit the photo into the stamp" heading
click "Cancel" button
wait 400
expect "Choose a photo" button
click "Save" button
wait 400
absent "Choose a photo" button
X
exit $bad
