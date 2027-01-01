#!/bin/sh
# bash tests/letter/fuzz.sh html|text|wire|talk|answers|mime|header|cal|card|crl|outlook|image|svg|pdf|json|bus|link|pgp|words|parts|split [seconds]: needs clang, from PATH or nixpkgs
# B: where to build. DIR: what it finds and keeps (B/fuzz/NAME). CORPUS: more examples, only read. seconds 0: only build
set -e
cd "$(dirname "$0")/../.."
what=$1; secs=${2:-60}; out=${B:-build}/fuzz; dir=${DIR:-$out/$what}
mkdir -p "$dir" "$out/lib"
run() { if command -v clang >/dev/null; then "$@"; else nix shell nixpkgs#clang -c "$@"; fi; }
flags="-std=gnu23 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=float-cast-overflow -fno-sanitize-recover=undefined -D__SANITIZE_ADDRESS__=1 -Isrc" # clang does not say so itself
exec 9>"$out/lib.lock"; flock 9 # two at a time would write one library
# The parts of the program that need no window, built once
lib=
newest=$(ls -t src/*/*.h | head -1)
for c in src/base/*.c src/crypto/*.c src/draw/*.c src/font/*.c src/html/*.c src/pim/*.c src/mail/jmap_map.c src/mail/draft_json.c src/mail/plain.c src/app/compose_split.c src/sys/wire.c src/sys/box.c src/sys/box_lock.c src/sys/box_image.c; do
    o=$out/lib/$(echo "$c" | tr / _ | sed 's/\.c$/.o/')
    { [ "$o" -nt "$c" ] && [ "$o" -nt "$newest" ]; } || run clang $flags -fsanitize=fuzzer-no-link -c -o "$o" "$c"
    lib="$lib $o"
done
cat > "$out/rest.c" <<'C'
#include "mail/mail.h"
#include "sys/sys.h"
__attribute__((weak)) char *secret_get(const char *a, const char *k) { (void)a; (void)k; return NULL; }
__attribute__((weak)) char *secret_read(const char *a, const char *k, SecretStatus *is) { char *s = secret_get(a, k); if (is) *is = s ? SECRET_READ : SECRET_ABSENT; return s; }
__attribute__((weak)) bool secret_set(const char *a, const char *k, const char *v) { (void)a; (void)k; (void)v; return false; }
__attribute__((weak)) void secret_del(const char *a, const char *k) { (void)a; (void)k; }
__attribute__((weak)) Account *account_get(int id) { (void)id; return NULL; }
__attribute__((weak)) void draft_free(Draft *d) { (void)d; } // no op with a draft is made here
__attribute__((weak)) void event_free(CalEvent *e) {
    char *s[] = {e->jid, e->uid, e->title, e->place, e->notes, e->url, e->zone, e->zone_odd, e->rrule};
    for (int i = 0; i < COUNT(s); i++) free(s[i]);
    for (int i = 0; i < e->guests.n; i++) { free(e->guests.v[i].name); free(e->guests.v[i].email); }
    vec_free(&e->guests); vec_free(&e->exdates); vec_free(&e->alarms);
    free(e);
}
C
rm -f "$out/lib.a"; ar rcs "$out/lib.a" $lib
from=tests/letter/fuzz.c; [ "$what" != pgp ] || from="-DLIBFUZZER tests/pgp/fuzz.c"
run clang $flags -fsanitize=fuzzer -DFUZZ_"$(echo "$what" | tr a-z A-Z)" -o "$out/fuzz_$what" $from "$out/rest.c" "$out/lib.a" -lm -lpthread
exec 9>&-
[ "$secs" != 0 ] || exit 0
case $what in html|words|parts|split) dict=-dict=tests/letter/html.dict ;; esac # the marks of quotations and what cuts HTML short: found by chance only after hours
exec "$out/fuzz_$what" $dict -max_total_time="$secs" -max_len="${LEN:-8192}" -timeout="${EACH:-60}" -rss_limit_mb=1500 -artifact_prefix="$out/crash_$what-" "$dir" $CORPUS
