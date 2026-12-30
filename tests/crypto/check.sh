#!/bin/sh
# The long check, from the top of the tree, inside nix develop: all of Wycheproof (as BoringSSL's source in nixpkgs
# carries it) and random cases with answers from OpenSSL through python's cryptography.
#   tests/crypto/check.sh [seed] [cases]     B=build/dir, SAN=1 as for make
#   tests/crypto/check.sh keep               writes tests/crypto/vectors.txt anew
set -e
B=${B:-build/crypto}
mkdir -p "$B"
py=$(nix build --no-link --print-out-paths --impure --expr 'with import (builtins.getFlake "nixpkgs") {}; python3.withPackages (p: [ p.cryptography ])')
w=$(nix build --no-link --print-out-paths nixpkgs#boringssl.src)/third_party/wycheproof_testvectors
make_vectors() { "$py/bin/python3" -I tests/crypto/make_vectors.py "$@"; }
if [ "$1" = keep ]; then
    make_vectors pick "$w" > "$B/pick.txt"
    cat tests/crypto/rfc.txt "$B/pick.txt" > tests/crypto/vectors.txt
    exit
fi
make_vectors wycheproof "$w" > "$B/wycheproof.txt"
seed=${1:-$(date +%s)}; echo "seed $seed"
make_vectors random "$seed" "${2:-100}" > "$B/random.txt"
dir=$B/obj; [ -z "$SAN" ] || dir=$B/san
[ "$(wc -l <"$B/wycheproof.txt")" -gt 5000 ] || { echo "check.sh: Wycheproof is not there, or its form has changed" >&2; exit 1; }
for t in crypto crypto_portable; do
    make -s B="$B" SAN="$SAN" T=$t test-one
    [ -x "$dir/tests/$t" ] || { echo "check.sh: no program at $dir/tests/$t" >&2; exit 1; }
    "$dir/tests/$t" "$B/wycheproof.txt" "$B/random.txt"
done
