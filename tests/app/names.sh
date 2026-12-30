#!/usr/bin/env bash
# What somebody gave a name is never translated (429): the mailbox "Travel" of the demo is a word of the interface, too, and
# used to be called „მოგზაურობა“ in the settings. Labels, rules and templates likewise, named like words that are translated.
#   tests/app/names.sh [program]
set -euo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
d=$(mktemp -d /tmp/fosta-names-XXXXXX); trap 'rm -rf "$d"' EXIT
export FOSTA_HOME_OK=1 HOME=$d XDG_CONFIG_HOME=$d/config XDG_DATA_HOME=$d/data XDG_CACHE_HOME=$d/cache LC_ALL=ka_GE.UTF-8
cat >"$d/1.txt" <<X
size 1280 1400 1
wait 300
expect "Travel" treeitem
cmd settings
click "შეტყობინებები" tab
wait 200
expect "შემოსულები" switch
scroll 900 700 0 300
wait 400
expect "Travel" switch
never "მოგზაურობა"
click "შაბლონები" tab
click "შაბლონის დამატება" button
wait 200
click "სახელი"
type Work
key esc
wait 100
key esc
wait 200
click "ჭდეები" tab
click "ახალი ჭდე"
type Work
key enter
wait 200
# While searching both are rows with a button, which says "Open" what
click "პარამეტრებში ძებნა"
type work
wait 300
expect "Work" label
never "სამსახური" label
quit
X
"$program" --demo --headless "$d/1.txt"
echo ok
