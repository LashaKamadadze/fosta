#!/bin/sh
# bash tests/net/fuzz.sh cert|staple|names|tls|record|http|dns|url [seconds]: needs clang, from PATH or nixpkgs
# B, DIR, CORPUS, and 0 seconds: as in tests/letter/fuzz.sh
set -e
cd "$(dirname "$0")/../.."
what=$1; secs=${2:-60}; out=${B:-build}/fuzz; dir=${DIR:-$out/$what}
mkdir -p "$dir"
crypto="src/crypto/hash.c src/crypto/curve.c src/crypto/rsa.c src/crypto/base64.c src/crypto/aead.c"
case $what in
cert | staple) src="src/crypto/x509.c $crypto" ;;
names) src="$crypto" ;;
tls) src="src/crypto/x509.c $crypto" ;;
record) src="src/net/tls.c src/crypto/x509.c $crypto" ;;
http) src="src/net/http.c src/net/url.c src/crypto/x509.c src/draw/inflate.c src/draw/image.c $crypto" ;;
dns) src="$crypto" ;;
url) src="src/net/url.c src/crypto/x509.c $crypto" ;;
esac
run() { if command -v clang >/dev/null; then "$@"; else nix shell nixpkgs#clang -c "$@"; fi; }
run clang -std=gnu23 -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined -Isrc \
    -DFUZZ_"$(echo "$what" | tr a-z A-Z)" -o "$out/fuzz_$what" tests/net/fuzz.c src/base/base.c $src -lm -lpthread
[ "$secs" != 0 ] || exit 0
SSL_CERT_FILE=/dev/null exec "$out/fuzz_$what" -max_total_time="$secs" -max_len="${LEN:-4096}" -timeout=120 -rss_limit_mb=1500 -artifact_prefix="$out/crash_$what-" "$dir" $CORPUS
