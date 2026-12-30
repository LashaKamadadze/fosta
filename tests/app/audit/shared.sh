#!/usr/bin/env bash
# What somebody else shares, in the whole program: tests/app/audit/shared.sh; like tests/app/server.sh:
# loopback: two throw-away accounts, every feature that touches a server, seen
# from the server's side each time (tests/app/live/*.py).
#   tests/app/server.sh [part of a test's name ...]
#   SAN=1            with the address and undefined behaviour sanitizers
#   PROGRAM=path     a driver that is built already (see tests/app/live.mk)
#   SHOTS=dir        where pictures of what went wrong go
#   KEEP=1           leaves the directory of the run (its name is printed)
# Needs nix (for the server), curl, openssl, python3. Nothing of yours is read or
# written, and no other server is ever asked.
set -euo pipefail
cd "$(dirname "$0")/../../.."
B=${B:-build/live-app/plain}; flags="-O2"
if [ -n "${SAN:-}" ]; then B=${B%/plain}/san; flags="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer"; export SLOW=${SLOW:-4}; fi
if [ -z "${PROGRAM:-}" ]; then make -s -j4 -f tests/app/live.mk B="$B" X="$flags"; PROGRAM=$B/driver; fi
export PROGRAM; PROGRAM=$(realpath "$PROGRAM")
export STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
export LIVE_DIR; LIVE_DIR=$(mktemp -d /tmp/fosta-app-XXXXXX)
[ -n "${KEEP:-}" ] && echo "in $LIVE_DIR" || trap 'rm -rf "$LIVE_DIR"' EXIT
export SHOTS=${SHOTS:-$PWD/build/live-app/shots} HOME=$LIVE_DIR ASAN_OPTIONS=detect_leaks=${LEAKS:-1}
tests/stalwart/isolated.sh bash -c '
  set -e
  tests/stalwart/server.sh start "$LIVE_DIR/server"
  set -a; . "$LIVE_DIR/server/env"; set +a
  exec python3 -B tests/app/audit/shared.py "$@"' live "$@"
