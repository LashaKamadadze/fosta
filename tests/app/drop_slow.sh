#!/usr/bin/env bash
# The data of a file that is dropped comes a while after the button has gone up. It goes to what was under it then, also
# when that has moved away; and to nobody when that has gone: tests/app/drop_slow.sh PROGRAM
set -euo pipefail
program=$(realpath "$1"); dir=$(mktemp -d /tmp/fosta-slow-XXXXXX); trap 'rm -rf "$dir"' EXIT
printf 'From: Ana <ana@example.org>\r\nTo: me@example.org\r\nSubject: Meant for House\r\nDate: Fri, 11 Dec 2026 08:00:00 +0000\r\n\r\nHello.\r\n' >"$dir/a.eml"
sed 's/Meant for House/Meant for Receipts/' "$dir/a.eml" >"$dir/b.eml"
cat >"$dir/s.txt" <<X
size 1400 900 1
wait 300
click "All inboxes" treeitem
key tab
click "All inboxes" treeitem
key shift+tab tab
key down down down down down down down down down down down down down down
lands "House" treeitem $dir/a.eml
key left
wait 300
absent "Letterpress" treeitem
arrives
expect "Imported 1 letter into House"
key right
wait 300
lands "Letterpress" treeitem $dir/a.eml
key left
wait 300
arrives
expect "It is no longer there."
never "Imported 1 letter into Letterpress"
# two on their way, and the first comes first: each to its own. The one that does not come is told of, and harms nobody
key right
wait 300
lands "Receipts" treeitem $dir/b.eml
lands "Spam" treeitem $dir/a.eml
lands "House" treeitem $dir/a.eml
fails 5
expect "This file could not be read."
arrives 3
expect "Imported 1 letter into Receipts"
arrives 4
expect "Imported 1 letter into Spam"
X
"$program" --demo --headless "$dir/s.txt" || { echo "FAILED  drop_slow"; exit 1; }
echo "ok      drop_slow"
