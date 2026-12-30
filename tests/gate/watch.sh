#!/usr/bin/env bash
# Runs the gate by itself: quick when the tree changed and then rested for ten minutes (or after an
# hour without a rest), full every hour and a half. Ends, with a few words, as soon as something is newly
# red or a full run is done.
#   tests/gate/watch.sh [minutes until the next full run]
set -uo pipefail
cd "$(dirname "$0")/../.."
g=build/gate; now=$(date +%s)
full_at=$((now + ${1:-90} * 60)) quick_at=$(stat -c %Y $g/quick.done 2>/dev/null || echo 0)
newest() { find src tests packaging Makefile flake.nix -type f ! -path '*/__pycache__/*' ! -path 'tests/gate/golden/*' -printf '%T@\n' | sort -n | tail -1 | cut -d. -f1; }
tell() { sed -n '/^[0-9]* green/,$p' "$1" | cut -c1-230; }
while :; do
    now=$(date +%s) last=$(newest)
    if [ "$now" -ge "$full_at" ]; then
        tests/gate/run.sh full --record >$g/full.log 2>&1; touch $g/quick.done
        echo "full"; tell $g/full.log; exit 0
    elif [ "$last" -gt "$quick_at" ] && { [ $((now - last)) -ge 600 ] || [ $((now - quick_at)) -ge 3600 ]; }; then
        touch $g/quick.done; quick_at=$now
        tests/gate/run.sh quick --record >$g/quick.log 2>&1
        if ! grep -q '^NEW RED: -' $g/quick.log; then echo "quick"; tell $g/quick.log; exit 0; fi
    fi
    sleep 60
done
