#!/usr/bin/env bash
# --theme, and the dark of a run without a screen, are for this run alone (557): the settings keep what was chosen, whatever else is
# changed meanwhile. A choice in the program counts and is kept.   tests/app/look.sh [program]
set -euo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
d=$(mktemp -d /tmp/fosta-look-XXXXXX); trap 'rm -rf "$d"' EXIT
export FOSTA_HOME_OK=1 HOME=$d XDG_CONFIG_HOME=$d/config XDG_DATA_HOME=$d/data XDG_CACHE_HOME=$d/cache LC_ALL=C.UTF-8
file=$d/config/fosta/settings; mkdir -p "$d/config/fosta"
was() { printf 'theme = %s\naccent = yellow\n' "$1" >"$file"; }
run() { cat >"$d/s.txt"; "$program" --demo "$@" --headless "$d/s.txt" --size 1280x860; }
kept() { grep -qx "theme = $1" "$file" || { echo "line ${BASH_LINENO[0]}: the file does not say theme = $1:"; grep theme "$file"; exit 1; }; grep -qx "accent = $2" "$file" || { echo "line ${BASH_LINENO[0]}: the accent was not written"; exit 1; }; }
other='wait 300
cmd settings
click "Look" tab
click "Viridian" radio
wait 600'

was dark; run --theme light <<X
check theme light
$other
check theme light
quit
X
kept dark viridian
was light; run <<X
check theme dark
$other
quit
X
kept light viridian
was system; run --theme dark <<X
check theme dark
$other
quit
X
kept system viridian
# The card that is chosen already is a choice as well: it ends the look of this run. The card says what is kept, not what is seen
was dark; run --theme light <<X
$other
check theme light
click "Dark" radio
check theme dark
wait 600
quit
X
kept dark viridian
was dark; run --theme light <<X
$other
click "Light" radio
check theme light
wait 600
quit
X
kept light viridian
was light; run --theme light <<X
$other
key esc
cmd theme
check theme dark
wait 600
quit
X
kept dark viridian
echo ok
