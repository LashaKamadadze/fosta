#!/usr/bin/env bash
# The mail engine against a real Stalwart, in a network that has nothing but
# loopback. Needs nix (for the server), curl, openssl, python3.
#   tests/stalwart/run.sh [quick|big|model|twins|killed|sends]
#     quick: without the large mailbox; big: only that; model: the real model
#     (mail.h) on the engine, instead of the engine by itself; twins: the same with
#     two accounts whose things have the same ids; killed: the program killed at any moment
#     while an event and a contact move from one account to the other (ROUNDS=40)
#   SAN=1 or TSAN=1: with the address and undefined or the thread sanitizer
#   VALGRIND=1: under valgrind
#   MAILS=20000: size of the large mailbox (not with quick)
# Builds in build/live (B=dir: elsewhere). Nothing of yours is read or written.
set -euo pipefail
cd "$(dirname "$0")/../.."
B=${B:-build/live}
flags="-O2"; kind=plain
[ -n "${SAN:-}" ] && { flags="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer"; kind=san; }
[ -n "${TSAN:-}" ] && { flags="-O1 -fsanitize=thread -Wno-tsan"; kind=tsan; }
test=live; case "${1:-}" in model|twins|killed|sends) test=$1 ;; esac
make -s -j4 -f tests/stalwart/live.mk T=$test O="$B/$kind" X="$flags"
export STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
dir=$(mktemp -d /tmp/fosta-live-XXXXXX)
pid=
clean() { # interrupted too: unshare takes everything inside with it, but heeds only KILL
  if [ -n "$pid" ]; then kill -KILL "$pid" || true; wait "$pid" || true; fi
  for _ in 1 2 3 4 5; do rm -rf "$dir" && break; sleep 0.3; done # its last writes may still come
} 2>/dev/null
trap clean EXIT
trap 'exit 130' INT TERM
export HOME=$dir/home XDG_DATA_HOME=$dir/home/data XDG_CACHE_HOME=$dir/home/cache XDG_CONFIG_HOME=$dir/home/config DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent
mkdir -p "$HOME"
run=("$B/$kind/$test" "$@")
[ -n "${VALGRIND:-}" ] && run=(valgrind -q --leak-check=full --errors-for-leak-kinds=definite --error-exitcode=9 "${run[@]}")
tests/stalwart/isolated.sh bash -c '
  dir=$1; shift
  tests/stalwart/server.sh start "$dir/server"
  set -a; . "$dir/server/env"; set +a
  case " $* " in *" quick "*|*" model "*|*" twins "*|*" killed "*|*" sends "*) ;; *) python3 tests/stalwart/fill.py "$URL" big "${MAILS:-20000}";; esac
  "$@"; code=$?
  if [ $code != 0 ] && [ -n "${KEEP_LOG:-}" ]; then cp "$dir/server/stalwart" "$KEEP_LOG"; fi
  exit $code' run "$dir" "${run[@]}" &
pid=$!
wait "$pid" && code=0 || code=$?
pid=
exit $code
