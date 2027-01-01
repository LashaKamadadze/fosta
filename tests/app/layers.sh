#!/bin/sh
# Whatever lies over the letters keeps every gesture to itself: tests/app/layers.sh PROGRAM [word ...]
# Each thing that can lie there times each thing a hand can do, in a narrow window and in a wide one, over the list and
# over a letter (layers.py). Without words it is the narrow window; layers_wide.sh is the wide one. With words only the cases that have all of them in their name; ALL=1: goes on after the first
here=$(cd "$(dirname "$0")" && pwd)
program=$(realpath "${1:-$here/../../build/fosta}")
[ $# -gt 0 ] && shift
[ $# -gt 0 ] || set -- "420 px"
exec python3 -B "$here/layers.py" "$program" "$@"
