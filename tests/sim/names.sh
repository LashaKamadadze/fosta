#!/usr/bin/env bash
# names.sh DIR: every function of libc that the objects in DIR use is one of ours (wraps.txt) or has been looked at (pure.txt). script_run is person.c's
set -euo pipefail
here=$(dirname "$0"); o=$(find "$1" -name '*.o' ! -path "$1/sim/*")
comm -23 <(nm -u $o | awk 'NF==2 && $1!="w"{print $2}' | sort -u) <(nm --defined-only -g $o "$1/sim/person.o" | awk 'NF==3{print $3}' | sort -u) |
    comm -23 - <(sed 's/#.*//' "$here/wraps.txt" "$here/pure.txt" | tr -s ' ' '\n' | sort -u) >"$1/unknown"
[ ! -s "$1/unknown" ] || { echo "src/ asks libc for something the simulator does not know. Put it in the place of wraps.txt, or, if it says nothing about the world, into pure.txt: $(tr '\n' ' ' <"$1/unknown")" >&2; exit 1; }
