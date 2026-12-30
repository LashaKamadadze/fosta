#!/usr/bin/env bash
# What a letter gives to other programs, by the clipboard and by a drag, into a GTK window in a sway of their own: its own
# pictures go along, those that are kept back leave no address behind, and nobody asks the world for anything while a
# recorder listens under every name.  tests/app/clipboard.sh      PROGRAM=driver FOSTA=program, SHOTS=dir
set -euo pipefail
case ${1:-} in */*) echo "needs a server, like server.sh; run it without a program"; exit 0 ;; esac
cd "$(dirname "$0")/../.."
B=${B:-build/live-app/plain}
if [ -z "${PROGRAM:-}" ]; then make -s -j4 -f tests/app/live.mk B="$B" >&2; PROGRAM=$B/driver; fi
PROGRAM=$(realpath "$PROGRAM") FOSTA=$(realpath "${FOSTA:-$(tests/tools/fresh.sh)}") HANDS=$(realpath "${HANDS:-build/wl/wl_input}")
STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
LAB=$(nix build --impure --no-link --print-out-paths --file tests/tools/wl_lab.nix)
LIVE_DIR=$(mktemp -d /tmp/fosta-clip-XXXXXX)
SHOTS=${SHOTS:-$PWD/build/live-app/shots}
export PROGRAM FOSTA HANDS STALWART LAB LIVE_DIR SHOTS PYTHONDONTWRITEBYTECODE=1
trap 'rm -rf "$LIVE_DIR"' EXIT
nix develop ~/.cache/fosta-dev -c tests/sys_env.sh nix shell nixpkgs#sway nixpkgs#grim -c env HOME="$LIVE_DIR" tests/stalwart/isolated.sh bash -c '
  set -e
  for d in /run/nscd /run/systemd/resolve; do [ -d $d ] && mount -t tmpfs none $d; done
  echo "nameserver 127.0.0.53" > "$LIVE_DIR/resolv.conf"
  real=$(readlink -m /etc/resolv.conf); mkdir -p "$(dirname "$real")" 2>/dev/null || true; [ -e "$real" ] || : > "$real"
  mount --bind "$LIVE_DIR/resolv.conf" "$real"
  ip addr add 93.184.216.34/32 dev lo
  python3 -B tests/app/letters/recorder.py names "$LIVE_DIR/hits" &
  tests/stalwart/server.sh start "$LIVE_DIR/server"
  python3 -B tests/app/letters/recorder.py web "$LIVE_DIR/hits" "$LIVE_DIR/server" &
  set -a; . "$LIVE_DIR/server/env"; set +a
  exec "$SYS_PYTHON" -B tests/app/clipboard.py' clipboard
