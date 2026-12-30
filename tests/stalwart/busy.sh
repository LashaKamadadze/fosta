#!/usr/bin/env bash
# Guests' free and busy times: the whole program against a real Stalwart, in
# a network that has nothing but loopback. The engine's side alone is in live.c.
#   tests/stalwart/busy.sh
#   PROGRAM=path   a driver that is built already (see tests/app/live.mk)
#   SHOTS=dir      where the pictures go
#   KEEP=1         leaves the directory of the run (its name is printed)
# Needs nix (for the server), curl, openssl, python3. Nothing of yours is read or written.
set -euo pipefail
cd "$(dirname "$0")/../.."
B=${B:-build/live-app/plain}
if [ -z "${PROGRAM:-}" ]; then make -s -j4 -f tests/app/live.mk B="$B"; PROGRAM=$B/driver; fi
export PROGRAM; PROGRAM=$(realpath "$PROGRAM")
export STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
export LIVE_DIR; LIVE_DIR=$(mktemp -d /tmp/fosta-busy-XXXXXX)
[ -n "${KEEP:-}" ] && echo "in $LIVE_DIR" || trap 'rm -rf "$LIVE_DIR"' EXIT
export SHOTS=${SHOTS:-$PWD/build/live-app/shots} HOME=$LIVE_DIR
mkdir -p "$SHOTS"
tests/stalwart/isolated.sh bash -c '
  set -e
  tests/stalwart/server.sh start "$LIVE_DIR/server"
  set -a; . "$LIVE_DIR/server/env"; set +a
  exec python3 -B tests/stalwart/busy.py "$@"' busy "$@"
