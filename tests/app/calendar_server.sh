#!/usr/bin/env bash
# The planner and other people: who shares a calendar with whom, and when guests are busy,
# seen by the program of one person and by the server for both. Needs what tests/app/server.sh needs.
#   tests/app/calendar_server.sh [part of a test's name ...]     PROGRAM=driver, KEEP=1, SAN=1
set -euo pipefail
case ${1:-} in */*) echo "needs a server, like server.sh; run it without a program"; exit 0 ;; esac
cd "$(dirname "$0")/../.."
B=${B:-build/calendar-live/plain}; flags="-O2"
if [ -n "${SAN:-}" ]; then B=${B%/plain}/san; flags="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer"; export SLOW=${SLOW:-4}; fi
if [ -z "${PROGRAM:-}" ]; then make -s -j4 -f tests/app/live.mk B="$B" X="$flags" >&2; PROGRAM=$B/driver; fi
export PROGRAM; PROGRAM=$(realpath "$PROGRAM")
export STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
export LIVE_DIR; LIVE_DIR=$(mktemp -d /tmp/fosta-plan-XXXXXX)
[ -n "${KEEP:-}" ] && echo "in $LIVE_DIR" || trap 'rm -rf "$LIVE_DIR"' EXIT
export SHOTS=${SHOTS:-$PWD/build/calendar-live/shots} HOME=$LIVE_DIR ASAN_OPTIONS=detect_leaks=${LEAKS:-1}
tests/stalwart/isolated.sh bash -c '
  set -e
  tests/stalwart/server.sh start "$LIVE_DIR/server"
  set -a; . "$LIVE_DIR/server/env"; set +a
  exec python3 -B tests/app/calendar_server.py "$@"' plan "$@"
