#!/usr/bin/env bash
# Words that are dropped into a text, and come only when another text stands at the same place: they belong to the first one
# and to no other: tests/app/drop_text_slow.sh PROGRAM
set -euo pipefail
program=$(realpath "$1"); dir=$(mktemp -d /tmp/fosta-words-XXXXXX); trap 'rm -rf "$dir"' EXIT
echo "not a picture" >"$dir/no.png"
cat >"$dir/s.txt" <<X
size 1400 1000 1
wait 300
cmd settings
wait 300
click "Templates" tab
wait 300
click "Add a template"
wait 300
click "Name" text
type First one
lands "Text" text text/plain Late words
click "Back"
wait 300
click "Add a template"
wait 300
arrives 1
expect "It is no longer there."
never "Late words"
lands "Text" text text/plain In time
arrives 2
wait 100
tells "Text" In time
# a picture that is dropped there is looked at, and not forgotten in the same frame
drop "Text" text $dir/no.png
expect "This picture could not be read."
# a field of a form is another one when the form was opened for something else
lands "Name" text text/plain Late name
click "Back"
wait 300
click "Add a template"
wait 300
arrives 3
wait 300
never "Late name"
lands "Name" text text/plain Good name
arrives 4
expect "Good name"
X
"$program" --demo --headless "$dir/s.txt" || { echo "FAILED  drop_text_slow"; exit 1; }
echo "ok      drop_text_slow"
