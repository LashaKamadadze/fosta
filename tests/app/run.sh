#!/bin/sh
# Drives the whole program through the scripts in this directory, without a
# screen: tests/app/run.sh [program] [script ...]
here=$(cd "$(dirname "$0")" && pwd)
program=${1:-$here/../../build/fosta}
program=$(realpath "$program")
[ $# -gt 0 ] && shift
[ $# -gt 0 ] || set -- "$here"/*.txt
# The made-up mailbox is dated from now on back, so its order depends on the hour: here it is always the afternoon
[ -n "$TZ" ] || export TZ="XXX-$(( (39 - 1$(date -u +%H) + 100) % 24 ))"
. "$here/../tools/how.sh"
bad=0
for script in "$@"; do
    script=$(realpath "$script")
    name=$(basename "$script" .txt)
    if out=$(timeout 180 "$program" --demo --headless "$script" 2>&1); then
        echo "ok      $name"
    else
        code=$?
        bad=$((bad + 1))
        echo "FAILED  $name"
        how $code
        echo "$out" | tail -25 | sed 's/^/        /'
    fi
done
[ $bad = 0 ]
