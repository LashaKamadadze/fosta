#!/usr/bin/env bash
# More ways to get round Encrypt: a letter for later taken back, the switch to and fro, a clock that is wrong, a slow disk,
# files that were uploaded, letters wrapped twice; and files dropped on the list. tests/app/live/ways_more.py
#   tests/app/ways_more.sh [part of a test's name ...]      SAN, PROGRAM, SHOTS, KEEP: as in tests/app/server.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); so=$(mktemp -d /tmp/fosta-shims-XXXXXX); trap 'rm -rf "$so"' EXIT
sed -n "/slow.c\" <<'C'/,/^C\$/p" "$here/closing.sh" | sed '1d;$d' >"$so/slow.c"
nix develop ~/.cache/fosta-dev -c gcc -shared -fPIC -O1 -o "$so/slow.so" "$so/slow.c" -ldl
nix develop ~/.cache/fosta-dev -c gcc -shared -fPIC -O1 -o "$so/clock.so" "$here/../gate/clock.c" -ldl
CLOCK=$so/clock.so SLOW_SO=$so/slow.so RUN=ways_more.py "$here/withdraw.sh" "$@"
