#!/usr/bin/env bash
# The simulated server beside a real one: compare.sh STALWART [STYLE]     STYLE 0: as 0.15 answers, 1: as 1.3 (by the program's version when left out)
# In a network of its own (tests/stalwart/isolated.sh), and with one of the places for live tests, if this tree has them
set -euo pipefail
cd "$(dirname "$0")/../.."
export STALWART=$1 SIM=${SIM:-build/sim/sim/sim} HIDE_CHIP=1; style=${2:-}
[ -n "$style" ] || { "$STALWART" --version 2>&1 | grep -qE '(^|v| )1\.' && style=1 || style=0; }
export STYLE=$style LD; LD=$(mktemp -d /tmp/fosta-simcmp-XXXXXX); trap 'rm -rf "$LD"' EXIT; export HOME=$LD
tests/stalwart/isolated.sh bash -c '
  set -e
  tests/stalwart/server.sh start $LD/server; . $LD/server/env
  $SIM serve 18099 $STYLE & sleep .5
  exec python3 -B tests/sim/compare.py http://127.0.0.1:18099 $URL'
