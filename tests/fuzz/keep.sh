#!/usr/bin/env bash
# The examples that the fuzzers begin with, NAME.txz: the few that reach everything that is known to be reached.
#   tests/fuzz/keep.sh NAME [DIR ...]     adds what is in DIR (what a long run has found, real files) and keeps only what
#                                         reaches something new; writes the places reached into least.txt
# Long runs:  tests/letter/fuzz.sh NAME SECONDS, tests/net/fuzz.sh NAME SECONDS; the gate runs each for ten (step fuzz)
set -euo pipefail
name=$1; shift; dirs=(); for d in "$@"; do dirs+=("$(realpath "$d")"); done
cd "$(dirname "$0")/../.."
export B=${B:-build/fuzzing} SSL_CERT_FILE=/dev/null HOME=/nonexistent
unset XDG_DATA_DIRS XDG_CONFIG_DIRS # their paths would get into what is kept
kind=net; ! grep -q "FUZZ_${name^^}\b" tests/letter/fuzz.c && [ "$name" != pgp ] || kind=letter
[ -x "$B/fuzz/fuzz_$name" ] || sh "tests/$kind/fuzz.sh" "$name" 0
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT; mkdir "$t/old" "$t/new"
[ ! -e "tests/fuzz/$name.txz" ] || tar -xJf "tests/fuzz/$name.txz" -C "$t/old"
"$B/fuzz/fuzz_$name" -merge=1 -max_len=60000 -timeout=20 -rss_limit_mb=1500 -artifact_prefix="$B/fuzz/crash_$name-" "$t/new" "$t/old" "${dirs[@]}" >"$t/log" 2>&1 || { tail -5 "$t/log"; exit 1; }
if grep -rlaE "$(id -un)/|/home/|/nix/store" "$t/new" >"$t/mine"; then echo "left out, for they name places of this computer:"; cat "$t/mine"; xargs rm <"$t/mine"; fi
"$B/fuzz/fuzz_$name" -runs=0 -max_len=60000 -rss_limit_mb=1500 "$t/new" >"$t/log" 2>&1
n=$(grep -oE 'INITED +cov: [0-9]+' "$t/log" | grep -oE '[0-9]+$')
tar -C "$t/new" --sort=name --owner=0 --group=0 --mtime=@0 -cJf "tests/fuzz/$name.txz" .
touch tests/fuzz/least.txt
{ grep -v "^$name " tests/fuzz/least.txt || true; echo "$name $n"; } | sort >"$t/least"; cat "$t/least" >tests/fuzz/least.txt
echo "$name: $(find "$t/new" -type f | wc -l) examples, $(stat -c %s "tests/fuzz/$name.txz") bytes, $n places"
