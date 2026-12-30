#!/bin/sh
# Walks through the program as a person would, feature by feature:
#   tests/app/audit/run.sh PROGRAM [script ...]
# Pictures go to $SHOTS (build/audit/shots), so that somebody can look at them.
# A script may begin with "#args files/x.eml" (more arguments of the program; files/ is beside the
# scripts) and promise things about letters it wrote with `source`: "#= x.eml html has <b>" (sent.py).
here=$(cd "$(dirname "$0")" && pwd)
root=$(realpath "$here/../../..")
program=$(realpath "${1:-$root/build/audit/fosta}")
[ $# -gt 0 ] && shift
[ $# -gt 0 ] || set -- "$here"/*.txt
shots=${SHOTS:-$root/build/audit/shots}
mkdir -p "$shots"
ln -sfn "$here/files" "$shots/files"
. "$(dirname "$0")/../../tools/how.sh"
bad=0
for script in "$@"; do
    script=$(realpath "$script")
    name=$(basename "$script" .txt)
    if out=$(cd "$shots" && timeout "${LIMIT:-180}" "$program" --demo --headless "$script" $ARGS $(sed -n 's/^#args //p' "$script") 2>&1 &&
        { ! grep -q '^#= ' "$script" || python3 -B "$here/sent.py" "$script"; }); then
        echo "ok      $name"
        [ -n "$out" ] && echo "$out" | sed 's/^/        /'
    else
        code=$?
        bad=$((bad + 1))
        echo "FAILED  $name"
        how $code
        echo "$out" | tail -25 | sed 's/^/        /'
    fi
done
[ $bad = 0 ]
