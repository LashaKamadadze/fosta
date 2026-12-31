#!/usr/bin/env bash
# Does the simulator notice? Puts one mistake at a time (mutants.txt) into a copy of one file, links it with all the other objects,
# and gives it seeds until a rule breaks. Run it after sim.mk.
#   mutate.sh [part of a line ...]      N=4000 seeds at most, then SWEEPS="1 3 14 20": every fault at every step of these; J=6 at once, FROM=1, O=build/sim
#   X="-DSTORE_SPARE=1": as sim.mk was given it, for what is about a store that is written anew
#   LIST=file: other changes than mutants.txt, SEEDS="313 5722": only these seeds, and what comes of them (for trying a remedy)
set -uo pipefail
cd "$(dirname "$0")/../.."
O=${O:-build/sim} N=${N:-4000} J=${J:-6} FROM=${FROM:-1} M=${O:-build/sim}/mutant LIST=${LIST:-tests/sim/mutants.txt} SWEEPS=${SWEEPS-1 3 14 20}
wrap=$(tr -s ' \n' '\n\n' <tests/sim/wraps.txt | sed '/^$/d; s/^/-Wl,--wrap=/' | tr '\n' ' ')
mkdir -p "$M"; found=0; all=0
while IFS= read -r line; do
    case $line in '#'*|'') continue ;; esac
    if [ $# -gt 0 ]; then hit=; for w in "$@"; do case $line in *"$w"*) hit=1 ;; esac; done; [ -n "$hit" ] || continue; fi
    all=$((all + 1))
    file=$(python3 - "$line" "$M" <<'P'
import re, sys
p = [x.replace("\\|", "|").replace("\\n", "\n") for x in re.split(r"(?<!\\) \| ?", sys.argv[1], maxsplit=3)]
what, file, old, new = p + [""] * (4 - len(p))
s = open("src/" + file).read()
for a, b in zip(old.split(" ++ "), new.split(" ++ "), strict=True):  # several places at once
    if s.count(a) != 1: sys.exit(f"{what}: its text stands {s.count(a)} times in {file}")
    s = s.replace(a, b)
open(sys.argv[2] + "/m.c", "w").write(s); print(file)
P
    ) || { echo "SKIPPED"; continue; }
    what=${line%% | *} obj=$O/${file%.c}.o
    gcc -std=gnu23 -g -O2 ${X:-} -w -Isrc -I"src/$(dirname "$file")" -c -o "$M/m.o" "$M/m.c" || continue
    gcc -O2 -o "$M/sim" $(find "$O" -name '*.o' ! -path "$M/*" ! -path "$obj" ! -path "$O/app/script.o" ! -path "$O/app/main.o") "$M/m.o" $wrap -lm -lpthread || continue
    if [ -n "${SEEDS:-}" ]; then echo "$what"; for x in $SEEDS; do printf '    seed %s: ' "$x"; SIM_STRICT=1 "$M/sim" "$x" | tail -n 1 | cut -c1-260; done; continue; fi
    t=$(date +%s.%N); out=$(SIM_FIRST=1 "$M/sim" run "$FROM" "$N" "$J" 2>&1); s=$(awk "BEGIN{print $(date +%s.%N) - $t}")
    n=$(sed -n 's/^\([0-9]*\) seeds in.*/\1/p' <<<"$out")
    for b in $SWEEPS; do
        grep -q 'broke a rule' <<<"$out" && break
        out=$(SIM_FIRST=1 "$M/sim" sweep "$b" "$J" 2>&1); s=$(awk "BEGIN{print $(date +%s.%N) - $t}"); n="sweep $b, $(sed -n 's/^\([0-9]*\) seeds in.*/\1/p' <<<"$out")"
    done
    # Found means only that some rule broke. Whether it is the one that belongs to this mistake has to be read; and what the untouched program breaks as well proves nothing
    bad=$(sed -n 's/^FAILED: seed \([0-9]*\):.*/\1/p' <<<"$out" | tail -n 1)
    if [ -n "$bad" ] && { "$O/sim/sim" "$bad" || true; } | tail -n 1 | grep -q '^WRONG'; then printf 'NOT PROVEN: seed %s breaks a rule in the untouched program as well  %s\n' "$bad" "$what"; continue; fi
    if grep -q 'broke a rule' <<<"$out"; then found=$((found + 1)); printf 'FOUND  %6.1f s, %s seeds  %s\n%s\n' "$s" "$n" "$what" "$(grep -A60 'broke a rule' <<<"$out" | sed 1d | head -n 4)"
    else printf 'not found in %.1f s, %s seeds  %s\n' "$s" "$n" "$what"; fi
done <"$LIST"
echo "$found of $all found"
