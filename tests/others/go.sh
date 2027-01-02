#!/usr/bin/env bash
# go.sh SERVER LOG SCRIPT [part ...]: a live test of tests/app/live (or of servers/) with the program against SERVER (cyrus, james, beside)
# Waits for one of the places that all live tests on this machine share (build/notes/live.sh)
here=$(dirname "$(realpath "$0")"); top=$(realpath "$here/../.."); s=$1 l=$2 r=$3; shift 3
root=$(cat "$top/.project" 2>/dev/null || echo "$top"); mkdir -p "$root/build/notes/slots" # where the places are that everybody shares
mkdir -p "$top/log/$l"; export PROGRAM=${PROGRAM:-$top/b/live/driver} SHOTS=$top/log/$l FOSTA_PATIENCE=${FOSTA_PATIENCE:-2} HANDS=$root/build/lead-n/probe/wl_input LC_ALL=C.UTF-8 PYTHONPATH=$top/tests/app/live
[ -f "$here/$r" ] || r=../app/live/$r
export KEEP=$top/log/$l/run; [ ! -e "$KEEP" ] || mv "$KEEP" "$KEEP.$(date +%H%M%S)"
while :; do
  most=8; pgrep -f 'gate.py full --record' >/dev/null && most=4
  for i in $(seq $most); do
    exec 8>"$root/build/notes/slots/$i"
    if flock -n 8; then
      timeout "${LIMIT:-900}" "$here/try.sh" "$s" python3 -uB "$here/$r" "$@" >"$top/log/$l.log" 2>&1 8>&-; code=$?; echo "exit $code" >>"$top/log/$l.log"; exit $code
    fi
  done
  sleep 3
done
