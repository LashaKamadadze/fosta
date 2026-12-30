#!/usr/bin/env bash
# Runs a script in slow motion (film.c says what it can do more than docs/headless.md):
#   film.sh SCRIPT [--size 1280x800] [--scale 1] [--theme light]
#   film.sh build          only builds, and prints the path of the program
#   film.sh sheet OUT.png WxH+X+Y COLUMNS PICTURE ...   lays pictures side by side, with their milliseconds
# Uses the objects of tests/tools/fresh.sh; FILM=path takes a program that is already there.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); root=$(cd "$here/../../.." && pwd)
if [ "${1:-}" = sheet ]; then
    out=$2 crop=$3 cols=$4; shift 4
    args=()
    for p in "$@"; do ms=${p%.png}; ms=${ms##*-}; args+=(\( "$p" -gravity northwest -crop "$crop" +repage -gravity north -background '#000' -splice 0x18 -fill white -pointsize 13 -annotate +0+2 "$((10#$ms)) ms" \)); done
    magick "${args[@]}" miff:- | magick montage - -tile "${cols}x" -geometry +4+4 -background "#555" "$out"; exit
fi
if [ -z "${FILM:-}" ]; then
    "$root/tests/tools/fresh.sh" >/dev/null
    B=$root/build/qa; F=$root/build/feel; mkdir -p "$F"
    exec 8>"$B/lock"; flock 8
    if [ ! -e "$F/film" ] || [ "$B/fosta" -nt "$F/film" ] || [ "$here/film.c" -nt "$F/film" ]; then
        nix develop ~/.cache/fosta-dev -c gcc -std=gnu23 -O2 -g -Wall -Wextra -Wno-missing-field-initializers -I"$root/src" -o "$F/film" "$here/film.c" \
            $(find "$B" -name '*.o' -not -path '*/obj/*' -not -name script.o) -Wl,--wrap=now_s,--wrap=loop_step,--wrap=win_present,--wrap=ui_begin -lm -lpthread
    fi
    exec 8>&-
    FILM=$F/film
fi
[ "${1:-}" = build ] && { echo "$FILM"; exit; }
exec "$FILM" --demo --headless "$@"
