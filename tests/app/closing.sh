#!/usr/bin/env bash
# Closing and ending in the wrong moment: a letter closed while it is being sent, the window
# closed into the tray, the program killed, a disk that takes its time. Found by "chaos".
#   tests/app/closing.sh [part of a test's name ...]     PROGRAM=driver FOSTA=program, KEEP=1
# A server on this machine without a network, a sway without a screen, a session bus of its own.
set -euo pipefail
case ${1:-} in */*) echo "needs a server, like server.sh; run it without a program"; exit 0 ;; esac
cd "$(dirname "$0")/../.."
B=${B:-build/live-app/plain}
if [ -z "${PROGRAM:-}" ]; then make -s -j4 -f tests/app/live.mk B="$B" >&2; PROGRAM=$B/driver; fi
PROGRAM=$(realpath "$PROGRAM") FOSTA=$(realpath "${FOSTA:-$(tests/tools/fresh.sh)}") HANDS=${HANDS:-$PWD/build/wl/wl_input}
STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
LIVE_DIR=$(mktemp -d /tmp/fosta-closing-XXXXXX)
SHOTS=${SHOTS:-$PWD/build/live-app/shots}
export RUN=${RUN:-closing.py} PROGRAM FOSTA HANDS STALWART LIVE_DIR SHOTS PYTHONDONTWRITEBYTECODE=1
[ -n "${KEEP:-}" ] && echo "in $LIVE_DIR" || trap 'rm -rf "$LIVE_DIR"' EXIT
# A disk that hangs: fsync waits for as long as $SLOW_DISK exists, and fails when it says so
cat >"$LIVE_DIR/slow.c" <<'C'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int hold(int fd) { // only what the program keeps, not the pictures of the tests
    char link[64], path[4096];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, sizeof path - 1);
    path[n > 0 ? n : 0] = 0;
    if (!strstr(path, "/data/")) return 0;
    const char *p = getenv("SLOW_DISK");
    char c = 0;
    int said = 0;
    for (;;) {
        int f = p ? open(p, O_RDONLY | O_CLOEXEC) : -1;
        if (f < 0) return 0;
        c = 0;
        if (read(f, &c, 1) < 0) c = 0;
        close(f);
        if (c == 'f') { errno = ENOSPC; return -1; }
        if (!said++ && gettid() == getpid()) { fprintf(stderr, "THE INTERFACE WAITS FOR THE DISK: %s\n", path); void *b[20]; backtrace_symbols_fd(b, backtrace(b, 20), 2); }
        usleep(20000);
    }
}
int fsync(int fd) { if (hold(fd)) return -1; return ((int (*)(int))dlsym(RTLD_NEXT, "fsync"))(fd); }
int fdatasync(int fd) { if (hold(fd)) return -1; return ((int (*)(int))dlsym(RTLD_NEXT, "fdatasync"))(fd); }
C
nix develop ~/.cache/fosta-dev -c gcc -shared -fPIC -O1 -o "$LIVE_DIR/slow.so" "$LIVE_DIR/slow.c" -ldl
nix develop ~/.cache/fosta-dev -c tests/sys_env.sh nix shell nixpkgs#sway nixpkgs#grim -c env HOME="$LIVE_DIR" tests/stalwart/isolated.sh bash -c '
  set -e
  tests/stalwart/server.sh start "$LIVE_DIR/server"
  set -a; . "$LIVE_DIR/server/env"; set +a
  exec "$SYS_PYTHON" -B "tests/app/${RUN:-closing.py}" "$@"' closing "$@"
