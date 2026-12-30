#!/usr/bin/env bash
# The whole program with the monkey (monkey.c) in it: prints its path. monkey.sh [san]
# Others edit the tree all the time, and objects of two moments linked together crash on their
# own account. So the sources are copied, compiled there, and only a copy that has compiled as
# a whole becomes the "good" one that is linked. Used by monkey.py.
set -euo pipefail
cd "$(dirname "$0")/../.."
kind=${1:-qa}; C=$PWD/build/chaos; O=$C/bin
mkdir -p "$O" "$C/work" "$C/good"; exec 9>"$C/lock"; flock 9
dev() { nix develop ~/.cache/fosta-dev -c "$@"; }
copy() { nix shell nixpkgs#rsync -c rsync -a --delete "$@"; }
flags="-std=gnu23 -O2 -g -Wall -Wextra -Wshadow -Wno-missing-field-initializers -Isrc"; san=
[ "$kind" = san ] && { flags="$flags -fsanitize=address,undefined -fno-omit-frame-pointer -O1"; san=SAN=1; }
copy src packaging Makefile LICENSE NOTICE "$C/work/"
if (cd "$C/work" && dev make -s -j4 B="o-$kind" $san "o-$kind/fosta") >"$O/$kind-make.log" 2>&1; then copy "$C/work/src" "$C/work/o-$kind" "$C/good-$kind/"
else echo "the tree does not build just now, the last good one is used: $(grep -m1 -E 'error|undefined' "$O/$kind-make.log")" >&2; fi
G=$C/good-$kind
[ -d "$G" ] || { echo "there is no good build yet" >&2; exit 1; }
wrap=
for f in clock_gettime time poll nanosleep usleep sysconf pthread_create pthread_cond_wait pthread_cond_timedwait pthread_cond_signal pthread_cond_broadcast random_bytes timerfd_settime ui_new ui_free; do wrap="$wrap -Wl,--wrap=$f"; done
objects=$(cd "$G" && find src -name '*.c' | grep -vE 'src/(wl/headless|app/script)\.c$' | sed "s,^src/\(.*\)c$,o-$kind/\1o,")
t=$O/new-$$-$kind
(cd "$G" && dev gcc $flags $wrap -rdynamic -o "$t" "$C/../../tests/tools/monkey.c" "$C/../../tests/tools/monkey_win.c" $objects -lm -lpthread) >"$O/$kind.log" 2>&1 ||
    { echo "the monkey does not link: $(grep -m1 -E 'error|undefined' "$O/$kind.log")" >&2; rm -f "$t"; readlink -f "$O/last-$kind"; exit 0; }
n=$(sha256sum "$t" | cut -c1-10); mv "$t" "$O/$kind-$n"; ln -sfn "$kind-$n" "$O/last-$kind"
ls -t "$O/$kind"-[0-9a-f]* | tail -n +5 | xargs -r rm -f
readlink -f "$O/last-$kind"
