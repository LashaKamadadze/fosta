#!/bin/sh
# Names defined in more than one object file: tests/tools/clash.sh BUILD_DIR
# Objects whose source is gone (renamed, deleted) do not count: nothing links them any more
cd "$(dirname "$0")/../.." || exit 2
find "${1:-build}" -name '*.o' ! -path '*/tests/*' | while read -r o; do
    name=${o%.o}; dir=${name%/*}
    [ -e "src/${dir##*/}/${name##*/}.c" ] && echo "$o"
done | xargs nm -A --defined-only | awk '$2 ~ /^[TDBR]$/ {split($1, a, ":"); print $3, a[1]}' |
    sort | awk '{n[$1]++; f[$1] = f[$1] " " $2} END {bad = 0; for (k in n) if (n[k] > 1) {print k ":" f[k]; bad = 1} exit bad}'
