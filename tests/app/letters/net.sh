#!/usr/bin/env bash
# Does a letter reach the network without permission? The whole collection of tests/letters is
# delivered to a throw-away Stalwart and opened in the real program, in a network of its own in
# which every name leads to a recorder that writes down each question and each connection.
#   tests/app/letters/net.sh [name of a letter ...]      first: tests/letters/letters.py make
#   LETTERS=dir PERMIT="subject;subject"   other letters, and those whose pictures are allowed; THEME=light
#   FAULT=always   a fault made on purpose, pictures without permission: must end red (tests/app/letters/proof.sh)
#   PROGRAM=path   a driver that is built already (tests/app/live.mk)
set -euo pipefail
cd "$(dirname "$0")/../../.."
B=build/letters/live
if [ -z "${PROGRAM:-}" ]; then nix develop ~/.cache/fosta-dev -c make -s -j4 -f tests/app/live.mk B="$B" X=-O2; PROGRAM=$B/driver; fi
export PROGRAM; PROGRAM=$(realpath "$PROGRAM")
export STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
export LIVE_DIR; LIVE_DIR=$(mktemp -d /tmp/fosta-letters-XXXXXX)
trap 'rm -rf "$LIVE_DIR"' EXIT
export SHOTS=${SHOTS:-$PWD/build/letters/net} HOME=$LIVE_DIR
tests/stalwart/isolated.sh bash -c '
  set -e
  # names are asked through these sockets of the host too: only the recorder may answer
  for d in /run/nscd /run/systemd/resolve; do [ -d $d ] && mount -t tmpfs none $d; done
  echo "nameserver 127.0.0.53" > "$LIVE_DIR/resolv.conf"
  real=$(readlink -m /etc/resolv.conf); mkdir -p "$(dirname "$real")" 2>/dev/null || true; [ -e "$real" ] || : > "$real"
  mount --bind "$LIVE_DIR/resolv.conf" "$real"
  ip addr add 93.184.216.34/32 dev lo # what counts as an address of the world; it leads nowhere else here
  python3 -B tests/app/letters/recorder.py names "$LIVE_DIR/hits" &
  tests/stalwart/server.sh start "$LIVE_DIR/server"
  python3 -B tests/app/letters/recorder.py web "$LIVE_DIR/hits" "$LIVE_DIR/server" &
  set -a; . "$LIVE_DIR/server/env"; set +a
  exec python3 -B tests/app/letters/net.py "$@"' net "$@"
