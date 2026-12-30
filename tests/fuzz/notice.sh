#!/usr/bin/env bash
# Would the fuzzers notice? Breaks the program in one place at a time (notice.txt) and lets the fuzzer have it, with the examples that are kept.
#   B=/tmp/x tests/fuzz/notice.sh [NAME [SECONDS]]      NAME: of a fuzzer, all: every one; SECONDS for each: 45
# "at once": an example that is kept shows it. What goes unseen is a thing that nobody guards: give the fuzzer a check, or an example
set -euo pipefail
cd "$(dirname "$0")/../.."
want=${1:-all}; secs=${2:-45}; export B=${B:-build/fuzzing} HOME=/nonexistent
o=$(realpath -m "$B")/fuzz; w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
clang() { if type -P clang >/dev/null; then command clang "$@"; else HOME=$(getent passwd "$(id -un)" | cut -d: -f6) nix shell nixpkgs#clang -c clang "$@"; fi; }
flags="-std=gnu23 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=float-cast-overflow -fno-sanitize-recover=undefined -D__SANITIZE_ADDRESS__=1 -Isrc"
seen=0; all=0; last=
while IFS=$'\t' read -r name what file from to; do
    case $name in ''|'#'*) continue ;; esac
    [ "$want" = all ] || [ "$want" = "$name" ] || continue
    if [ "$name" != "$last" ]; then HOME=$(getent passwd "$(id -un)" | cut -d: -f6) bash tests/letter/fuzz.sh "$name" 0; last=$name; rm -rf "$w/ex"; mkdir "$w/ex"; tar -xJf "tests/fuzz/$name.txz" -C "$w/ex"; fi
    python3 -I - "src/$file" "$w/m.c" "$from" "$to" <<'P'
import re, sys
s = open(sys.argv[1]).read(); a, b = (re.sub(r"\\(\\?)n", lambda m: "\\n" if m[1] else "\n", x) for x in sys.argv[3:5]) # \\n: the two signs themselves
if s.count(a) != 1: sys.exit(f"{sys.argv[1]}: {s.count(a)} times: {a}")
open(sys.argv[2], "w").write(s.replace(a, b))
P
    clang $flags -I"src/$(dirname "$file")" -fsanitize=fuzzer-no-link -c -o "$w/m.o" "$w/m.c"
    cp "$o/lib.a" "$w/m.a"; ar d "$w/m.a" "$(echo "src/$file" | tr / _ | sed 's/\.c$/.o/')"
    clang $flags -fsanitize=fuzzer -DFUZZ_"${name^^}" -o "$w/f" tests/letter/fuzz.c "$o/rest.c" "$w/m.o" "$w/m.a" -lm -lpthread
    all=$((all + 1)); t0=$(date +%s); mkdir -p "$w/n"
    if ! "$w/f" -runs=0 -max_len=60000 -timeout=20 -rss_limit_mb=1500 -artifact_prefix="$w/" "$w/ex" >"$w/log" 2>&1; then r="at once"; seen=$((seen + 1))
    elif ! "$w/f" -max_total_time=$((secs + $(date +%s) - t0)) -max_len=8192 -timeout=20 -rss_limit_mb=1500 -artifact_prefix="$w/" $([ -e tests/letter/html.dict ] && echo -dict=tests/letter/html.dict) "$w/n" "$w/ex" >"$w/log" 2>&1; then r="after $(($(date +%s) - t0)) s"; seen=$((seen + 1))
    else r="UNSEEN"; fi
    rm -rf "$w/n"
    printf '%-6s %-10s %s\n' "$name" "$r" "$what"
done < <(grep -v '^#' tests/fuzz/notice.txt)
echo "$seen of $all noticed"
[ "$seen" = "$all" ]
