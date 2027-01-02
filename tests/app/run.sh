#!/bin/sh
# Drives the whole program through the scripts in this directory, without a
# screen: tests/app/run.sh [program] [script ...]
here=$(cd "$(dirname "$0")" && pwd)
program=${1:-$here/../../build/fosta}
program=$(realpath "$program")
[ $# -gt 0 ] && shift
[ $# -gt 0 ] || set -- "$here"/*.txt
# The made-up mailbox is dated from now on back, so its order depends on the hour: here it is always the afternoon
[ -n "$TZ" ] || export TZ="XXX-$(( (39 - 1$(date -u +%H) + 100) % 24 ))"
# They read a clock with AM and PM: where no language is set, or the C of a build, that is the one they were written in
case ${LC_ALL:-$LANG} in "" | C* | POSIX) unset LC_ALL; export LANG=en_US.UTF-8 ;; esac
. "$here/../tools/how.sh"
bad=0
for script in "$@"; do
    script=$(realpath "$script")
    name=$(basename "$script" .txt)
    zone=$(sed -n 's/^# zone //p' "$script") # for one that is about another zone
    if out=$(TZ=${zone:-$TZ} timeout 180 "$program" --demo --headless "$script" 2>&1); then
        echo "ok      $name"
    else
        code=$?
        bad=$((bad + 1))
        echo "FAILED  $name"
        how $code
        echo "$out" | tail -25 | sed 's/^/        /'
    fi
done
[ $bad = 0 ]
