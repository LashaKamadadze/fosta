#!/usr/bin/env bash
# The button for larger text stays under the pointer that presses it, from 100 to 150 % and back, and nothing else is
# pressed on the way (449): all below it moves when the text grows.   tests/app/text_size.sh [program]
set -euo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
d=$(mktemp -d /tmp/fosta-size-XXXXXX); trap 'rm -rf "$d"' EXIT
export FOSTA_HOME_OK=1 HOME=$d XDG_CONFIG_HOME=$d/config XDG_DATA_HOME=$d/data XDG_CACHE_HOME=$d/cache LC_ALL=C.UTF-8
file=$d/config/fosta/settings
press() { # NAME X Y, four times: by its name, then where the pointer is
    { echo "size 1280 800 1"; echo "wait 300"; echo "cmd settings"; echo 'click "Look" tab'; echo "wait 400"; echo "click \"$1\" button"; echo "wait 400"
      for _ in 1 2 3; do echo "click $2 $3"; echo "wait 400"; done; echo quit; } >"$d/s.txt"
    "$program" --demo --headless "$d/s.txt"
}
says() { grep -qx "$1" "$file" || { echo "the settings do not say $1:"; grep -E "text_scale|density" "$file"; exit 1; }; }
press "Larger text" 1040 132; says "text_scale = 1.5"; says "density = normal"
press "Smaller text" 936 132; says "text_scale = 1"; says "density = normal"
# In large text the four buttons of the list stand two and two (1051), so the third one is under the first, and all of them can be read
printf 'text_scale = 1.5\nlanguage = en\n' >"$file"
printf '%s\n' "size 1280 900 1" "wait 300" "cmd settings" "wait 300" "scroll 800 500 0 3000" "wait 400" "click 640 741" "wait 300" 'click "Star" menuitem' "wait 600" quit >"$d/s.txt"
"$program" --demo --headless "$d/s.txt"
says "list.buttons = toggle-read snooze star archive"
echo ok
