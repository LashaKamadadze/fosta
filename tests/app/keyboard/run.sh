#!/bin/sh
# Walks through every view with Tab alone and writes what it met into
# docs/keyboard.md, between the marks there.
#   tests/app/keyboard/run.sh [build directory] [view ...]
# With views named it only prints; STOPS=1 lists the stops, too. Needs python3 and the program's object files,
# which it brings up to date in the build directory (build/keyboard).
here=$(cd "$(dirname "$0")" && pwd)
root=$(realpath "$here/../../..")
cd "$root" || exit 1
B=${1:-build/keyboard}
[ $# -gt 0 ] && shift
mkdir -p "$B"
objects=$(ls src/*/*.c | sed "s#^src/\(.*\)\.c#$B/\1.o#")
make -j4 -s B="$B" $objects || exit 1
gcc -std=gnu23 -O1 -Isrc -c -o "$B/probe.o" "$here/probe.c" || exit 1
gcc -shared -fPIC -o "$B/clock.so" tests/gate/clock.c || exit 1
wrap=
for f in ui_begin ui_focus_ring dl_border headless_shot headless_event; do wrap="$wrap -Wl,--wrap=$f"; done
gcc $wrap -o "$B/walker" $objects "$B/probe.o" -lm -lpthread || exit 1
exec python3 -I "$here/walk.py" "$B" "$@"
