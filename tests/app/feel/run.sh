#!/usr/bin/env bash
# Runs the scripts of this directory in slow motion (film.c): run.sh [script ...]
here=$(cd "$(dirname "$0")" && pwd)
FILM=${FILM:-$("$here/film.sh" build)}; export FILM
[ $# -gt 0 ] || set -- "$here"/*.txt
. "$here/../../tools/how.sh"
bad=0
for script in "$@"; do
    if out=$(timeout 250 "$here/film.sh" "$script" 2>&1); then echo "ok      $(basename "$script" .txt)"
    else code=$?; bad=$((bad + 1)); echo "FAILED  $(basename "$script" .txt)"; how $code; echo "$out" | tail -5 | sed 's/^/        /'; fi
done
[ $bad = 0 ]
