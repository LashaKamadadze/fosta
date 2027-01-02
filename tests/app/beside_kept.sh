#!/usr/bin/env bash
# The day beside the mail stands after a new start as it stood: open or shut, as wide as it was dragged, its hours as tall.
#   tests/app/beside_kept.sh [program]
set -euo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
d=$(mktemp -d /tmp/fosta-beside-XXXXXX); trap 'rm -rf "$d"' EXIT
export FOSTA_HOME_OK=1 HOME=$d XDG_CONFIG_HOME=$d/config XDG_DATA_HOME=$d/data XDG_CACHE_HOME=$d/cache LC_ALL=C.UTF-8 DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent/bus
run() { printf '%s\n' "size 1600 900 1" "wait 500" "$@" quit >"$d/s.txt"; "$program" --demo --headless "$d/s.txt" || { echo "FAILED  beside_kept"; exit 1; }; }
run "check beside shut" 'key ctrl+shift+\' "wait 400" "drag 1300 600 1200 600" "wait 200" "check beside 400" "hold ctrl" "scroll 1450 600 0 -80" "check hour 56"
run "check beside 400" "check hour 56" 'key ctrl+shift+\' "wait 400" "check beside shut"
run "check beside shut" 'key ctrl+shift+\' "wait 400" "check beside 400"
# Killed in the moment after the button was let go: that was dragged, and is kept. A thread writes it, and how long it takes is up to the disk: `saved` waits for what has been
# given to it by then, and not for what the settings would write by themselves a fifth of a second later
rm -rf "$d/data"
killed() {
    printf '%s\n' "size 1600 900 1" "wait 500" "$@" saved "print let go" "wait 5000" >"$d/s.txt"
    coproc "$program" --demo --headless "$d/s.txt"
    while read -r said <&"${COPROC[0]}"; do case $said in "let go"*) break ;; esac; done
    kill -9 "$COPROC_PID"; wait "$COPROC_PID" 2>/dev/null || true
}
killed "check beside 400" "drag 1200 600 1250 600"
run "check beside 350"
# a double click gives back the usual width, and that is kept as well
killed "check beside 350" "dclick 1250 600"
run "check beside 300"
echo "ok      beside_kept"
