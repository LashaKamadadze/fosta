#!/usr/bin/env bash
# A draft whose letter is to be encrypted after all, against a real Stalwart: tests/app/live/withdraw.py.
#   tests/app/withdraw.sh [part of a test's name ...]      SAN, PROGRAM, SHOTS, KEEP: as in tests/app/server.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
B=${B:-build/live-app/plain}; flags="-O2"
if [ -n "${SAN:-}" ]; then B=${B%/plain}/san; flags="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer"; export SLOW=${SLOW:-4}; fi
if [ -z "${PROGRAM:-}" ]; then make -s -j4 -f tests/app/live.mk B="$B" X="$flags"; PROGRAM=$B/driver; fi
export PROGRAM; PROGRAM=$(realpath "$PROGRAM")
export STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
export RUN=${RUN:-withdraw.py} LIVE_DIR; LIVE_DIR=$(mktemp -d /tmp/fosta-app-XXXXXX)
[ -n "${KEEP:-}" ] && echo "in $LIVE_DIR" || trap 'rm -rf "$LIVE_DIR"' EXIT
export SHOTS=${SHOTS:-$PWD/build/live-app/shots} HOME=$LIVE_DIR ASAN_OPTIONS=detect_leaks=${LEAKS:-1}
tests/stalwart/isolated.sh bash -c '
  set -e
  tests/stalwart/server.sh start "$LIVE_DIR/server"
  set -a; . "$LIVE_DIR/server/env"; set +a
  exec python3 -B "tests/app/live/${RUN:-withdraw.py}" "$@"' withdraw "$@"
