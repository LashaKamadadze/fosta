#!/usr/bin/env bash
# Takes new pictures as the right ones, by name, with a reason that stays in golden/accepted.tsv:
#   tests/gate/accept.sh NAME ... "why it looks different now"
# NAME is a state (inbox) or one picture of it (inbox-dark-2). The pictures are those of the last run
# that differed (build/gate/golden-new); look at build/gate/sheets/index.html before.
set -euo pipefail
cd "$(dirname "$0")/../.."
[ $# -ge 2 ] || { sed -n '2,5p' "$0"; exit 2; }
why=${*: -1}; names=("${@:1:$#-1}")
if [ ${#why} -lt 12 ] || [[ $why != *" "* ]]; then echo "say why, in a few words: \"$why\" is not a reason" >&2; exit 2; fi
mkdir -p tests/gate/golden
for n in "${names[@]}"; do
    [[ $n == *[\*\?]* || $n == all ]] && { echo "by name, please, one after another" >&2; exit 2; }
    found=
    for f in build/gate/golden-new/"$n".png build/gate/golden-new/"$n"-{dark,light}-[0-9].png; do
        [ -e "$f" ] || continue
        found=1; one=$(basename "$f" .png)
        build/gate/tools/python/bin/python3 -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).convert("RGB").save(sys.argv[2], lossless=True, quality=60, method=4)' "$f" "tests/gate/golden/$one.webp"
        printf '%s\t%s\t%s\n' "$(date +%F)" "$one" "$why" >>tests/gate/golden/accepted.tsv
        rm -f "$f" build/gate/sheets/"$one".*
        echo "accepted $one"
    done
    [ -n "$found" ] || { echo "no new picture is called $n (run tests/gate/run.sh golden-all:$n first)" >&2; exit 1; }
done
