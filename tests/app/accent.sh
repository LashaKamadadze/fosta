#!/usr/bin/env bash
# The accent colour (175): found by the search, chosen with the mouse and with the arrows, seen at once in the window behind,
# still there after a restart, and taken from the file when somebody edits that while the program runs.
#   tests/app/accent.sh [program]
set -euo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
d=$(mktemp -d /tmp/fosta-accent-XXXXXX); trap 'rm -rf "$d"' EXIT
export FOSTA_HOME_OK=1 HOME=$d XDG_CONFIG_HOME=$d/config XDG_DATA_HOME=$d/data XDG_CACHE_HOME=$d/cache LC_ALL=C.UTF-8
file=$d/config/fosta/settings
run() { "$program" --demo --theme light --headless "$1" --size 1280x860; }
kept() { grep -qx "accent = $1" "$file" || { echo "the file does not say accent = $1:"; grep accent "$file"; exit 1; }; }
differ() { ! cmp -s "$d/$1.png" "$d/$2.png" || { echo "$1 and $2 look the same"; exit 1; }; }

cat >"$d/1.txt" <<X
wait 500
shot $d/yellow.png
cmd settings
click "Search settings"
type accent
expect "Accent colour" label
key ctrl+a backspace
click "Look" tab
click "Viridian" radio
click "Close"
wait 400
shot $d/viridian.png
quit
X
run "$d/1.txt"; kept viridian; differ yellow viridian

# Still there, and one step to the right with the keyboard
cat >"$d/2.txt" <<X
wait 500
shot $d/again.png
cmd settings
click "Look" tab
click "Viridian" radio
key tab
key right
wait 600
quit
X
run "$d/2.txt"; kept moss; differ yellow again

# Edited by hand while the program runs. A word that is no colour changes nothing
cat >"$d/3.txt" <<X
wait 500
shot $d/moss.png
wait 2500
shot $d/plum.png
wait 2000
shot $d/nonsense.png
quit
X
( sleep 1.6; sed -i 's/^accent = .*/accent = plum/' "$file"; sleep 2; sed -i 's/^accent = .*/accent = chartreuse/' "$file" ) &
run "$d/3.txt"; wait
differ moss plum
cmp -s "$d/plum.png" "$d/nonsense.png" || { echo "a word that is no colour changed the look"; exit 1; }
echo ok
