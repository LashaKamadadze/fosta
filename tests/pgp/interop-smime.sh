#!/usr/bin/env bash
# S/MIME both ways with OpenSSL's cms, with a CA made for the test.
#   tests/pgp/interop-smime.sh BUILD_DIR     (needs nix; SAN=1 for the sanitizers)
set -u
unset out # nix develop exports it
root=$(cd "$(dirname "$0")/../.." && pwd); build=${1:-$root/build}; mkdir -p "$build"
PATH=$(nix build --no-link --print-out-paths nixpkgs#openssl | grep -v -- '-man$' | sed 's#$#/bin#' | tr '\n' ':')$PATH
tool=$build/pgp-tool
san=; [ -n "${SAN:-}" ] && san="-fsanitize=address,undefined"
(cd "$root" && gcc -std=gnu23 -O2 -g $san -Isrc -o "$tool" tests/pgp/tool.c src/pim/{pgp,smime,mime}*.c src/mail/{parts,plain}.c src/pim/charset.c src/draw/inflate.c src/base/base.c src/crypto/*.c -lm -lpthread) || exit 1
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
export HOME=$t/home XDG_DATA_HOME=$t/data XDG_CONFIG_HOME=$t/config XDG_CACHE_HOME=$t/cache SSL_CERT_FILE=$t/ca.crt
unset NIX_SSL_CERT_FILE
good=0; bad=0
ok() { # what, expected exit code, expected text in the output, command...
  local what=$1 want=$2 text=$3 said=$t/said; shift 3
  "$@" >"$said" 2>&1 </dev/null; local got=$?
  if [ "$got" = "$want" ] && { [ -z "$text" ] || grep -aqF -- "$text" "$said"; }; then good=$((good + 1)); else bad=$((bad + 1)); echo "FAILED $what ($got): $(tail -c 300 "$said")" | head -5; fi
}
same() { if cmp -s "$2" "$3"; then good=$((good + 1)); else bad=$((bad + 1)); echo "FAILED $1: the plaintext differs"; fi; }
cd "$t"
{ printf 'Content-Type: text/plain; charset=utf-8\r\n\r\nგამარჯობა, dear reader.\r\n'; } > part
cat > ext <<'X'
[ca]
basicConstraints=critical,CA:TRUE
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
[leaf]
basicConstraints=critical,CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment,keyAgreement
extendedKeyUsage=emailProtection
subjectKeyIdentifier=hash
authorityKeyIdentifier=keyid
subjectAltName=email:${ENV::MAIL}
X
export MAIL=none@x.ge
openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.crt -days 3650 -subj "/O=Test/CN=Test Root" -config <(printf '[req]\ndistinguished_name=d\n[d]\n'; cat ext) -extensions ca 2>/dev/null || exit 1
openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout sub.key -out sub.csr -subj "/O=Test/CN=Test Issuer" 2>/dev/null
openssl x509 -req -in sub.csr -CA ca.crt -CAkey ca.key -out sub.crt -days 3000 -extfile ext -extensions ca 2>/dev/null
leaf() { # name, how to make the key, days
  export MAIL=$1@x.ge
  openssl genpkey $2 -out "$1.key" 2>/dev/null || return 1
  if [ "$1" = x25519 ]; then # cannot sign its own request
    openssl genpkey -algorithm ed25519 -out tmp.key; openssl req -new -key tmp.key -out "$1.csr" -subj "/CN=Leaf $1"
    openssl pkey -in "$1.key" -pubout -out "$1.pubkey"; force="-force_pubkey $1.pubkey"
  else openssl req -new -key "$1.key" -out "$1.csr" -subj "/CN=Leaf $1"; force=; fi
  openssl x509 -req -in "$1.csr" -CA sub.crt -CAkey sub.key -out "$1.crt" -days "${3:-365}" $force -extfile ext -extensions leaf 2>/dev/null
}
leaf rsa "-algorithm rsa -pkeyopt rsa_keygen_bits:2048"
leaf p256 "-algorithm ec -pkeyopt ec_paramgen_curve:P-256"
leaf p384 "-algorithm ec -pkeyopt ec_paramgen_curve:P-384"
leaf ed25519 "-algorithm ed25519"
leaf x25519 "-algorithm x25519"
leaf me "-algorithm rsa -pkeyopt rsa_keygen_bits:3072"
leaf mep256 "-algorithm ec -pkeyopt ec_paramgen_curve:P-256"
from() { printf 'From: %s@x.ge\r\n' "$1"; }

# ── PKCS #12, as different programs write it ─────────────────────
p12() { openssl pkcs12 -export -inkey "$1.key" -in "$1.crt" -certfile sub.crt -passout "pass:$2" -out "$1.p12" "${@:3}"; }
p12 me 'pä€𝄞ss' -legacy -certpbe PBE-SHA1-3DES -keypbe PBE-SHA1-3DES -macalg sha1; ok "p12 with Triple DES" 0 "" $tool p12 me.p12 'pä€𝄞ss'
rm -rf data; p12 me pw -legacy; ok "p12 with RC2 is refused in words" 1 "RC2" $tool p12 me.p12 pw
p12 me pw -keypbe AES-128-CBC -certpbe AES-192-CBC -macalg sha512; ok "p12 with AES-128 and 192" 0 "" $tool p12 me.p12 pw
rm -rf data; p12 me ''; ok "p12 without a passphrase" 0 "" $tool p12 me.p12 ''
rm -rf data; p12 me pw; ok "wrong passphrase" 1 "not the right passphrase" $tool p12 me.p12 px
for k in me rsa p256 p384 ed25519 x25519 mep256; do p12 $k pw; ok "p12 $k" 0 "" $tool p12 $k.p12 pw; done
cp -r data all; cp -r config allc

# ── They sign, we check ──────────────────────────────────────────
rm -rf data
for k in rsa p256 p384 ed25519; do
  for how in "" "-nodetach" "-noattr" "-keyopt rsa_padding_mode:pss" "-stream" "-nodetach -stream" "-keyid"; do
    [[ $how = *pss* && $k != rsa ]] && continue
    md=; [ $k = ed25519 ] && md="-md sha512"
    openssl cms -sign -binary -signer $k.crt -inkey $k.key -certfile sub.crt $md $how -in part -out body 2>log || { echo "openssl cannot sign: $k $how $(head -1 log)"; continue; }
    { from $k; cat body; } > m
    ok "openssl signs $k $how" 0 "sig=good signer=Leaf $k <$k@x.ge>" $tool smime-open m
    if [[ $how != *nodetach* ]]; then sed 's/dear/evil/' m > m2; ok "changed $k $how" 1 "sig=bad" $tool smime-open m2; fi
    sed "s/^From: .*/From: boss@x.ge\r/" m > m2; ok "wrong sender $k $how" 1 "sig=untrusted" $tool smime-open m2
  done
done
openssl cms -sign -binary -signer rsa.crt -inkey rsa.key -in part -out body; { from rsa; cat body; } > m
rm -rf data; ok "no way up to the root" 1 "sig=untrusted" $tool smime-open m
openssl cms -sign -binary -signer rsa.crt -inkey rsa.key -nocerts -in part -out body; { from rsa; cat body; } > m
ok "no certificate" 1 "sig=unknown-key" $tool smime-open m
openssl cms -sign -binary -signer rsa.crt -inkey rsa.key -certfile sub.crt -md sha1 -in part -out body; { from rsa; cat body; } > m
ok "SHA-1" 1 "SHA-1" $tool smime-open m
SSL_CERT_FILE=$t/rsa.crt ok "unknown root" 1 "sig=untrusted" $tool smime-open m2
openssl x509 -req -in rsa.csr -CA sub.crt -CAkey sub.key -out expired.crt -not_before 20200101000000Z -not_after 20210101000000Z -extfile ext -extensions leaf 2>/dev/null
openssl cms -sign -binary -signer expired.crt -inkey rsa.key -certfile sub.crt -in part -out body; { from mep256; cat body; } > m
ok "expired certificate" 1 "sig=expired" $tool smime-open m

# ── They encrypt, we open ────────────────────────────────────────
rm -rf data config; cp -r all data; cp -r allc config
for k in rsa p256 p384; do
  for c in -aes128 -aes192 -aes256 -des3 -aes-128-gcm -aes-256-gcm "-aes256 -keyid" "-aes256 -stream"; do
    for how in "" "-keyopt rsa_padding_mode:oaep" "-keyopt rsa_padding_mode:oaep -keyopt rsa_oaep_md:sha256" "-keyopt rsa_padding_mode:oaep -keyopt rsa_oaep_md:sha512 -keyopt rsa_mgf1_md:sha1" "-keyopt ecdh_kdf_md:sha256" "-keyopt ecdh_kdf_md:sha512"; do
      [[ $how = *rsa* && $k != rsa ]] && continue; [[ $how = *ecdh* && $k != p* ]] && continue
      [[ $c = *des3* && $k != rsa ]] && continue # wraps the key with Triple DES, which we do not read
      openssl cms -encrypt -binary $c -in part -recip $k.crt $how -out body 2>log || { echo "openssl cannot encrypt: $k $c $how $(tail -1 log)"; break 2; }
      { from a; cat body; } > m
      ok "openssl to us $k $c $how" 0 "encrypted=1 decrypted=1" $tool smime-open m
      $tool smime-open m > dec 2>/dev/null; same "openssl to us $k $c $how" dec part
    done
  done
done
openssl cms -encrypt -binary -aes256 -in part -out body me.crt p256.crt; { from a; cat body; } > m; ok "two recipients" 0 "decrypted=1" $tool smime-open m
openssl cms -sign -binary -signer rsa.crt -inkey rsa.key -certfile sub.crt -in part | openssl cms -encrypt -binary -aes256 -out body me.crt; { from rsa; cat body; } > m
ok "signed, then encrypted" 0 "encrypted=1 decrypted=1 sig=good" $tool smime-open m; $tool smime-open m > dec 2>/dev/null; same "signed, then encrypted" dec part
openssl cms -sign -binary -nodetach -signer rsa.crt -inkey rsa.key -certfile sub.crt -in part | openssl cms -encrypt -binary -aes256 -out body me.crt; { from rsa; cat body; } > m
ok "signed in one piece, then encrypted" 0 "encrypted=1 decrypted=1 sig=good" $tool smime-open m
mv data d2; mkdir -p data; cp -r d2/fosta data/ 2>/dev/null; rm -f data/fosta/keys/*.p8; ok "somebody else's letter" 1 "a certificate you do not have" $tool smime-open m; rm -rf data; mv d2 data

# ── We sign and encrypt, they read ───────────────────────────────
for k in rsa p256 p384 ed25519; do
  $tool smime-sign $k@x.ge < part > sig.der; ok "we sign $k" 0 "successful" openssl cms -verify -binary -inform DER -in sig.der -content part -CAfile ca.crt -out /dev/null
  { from $k; printf 'Content-Type: multipart/signed; protocol="application/pkcs7-signature"; boundary=b\r\n\r\n--b\r\n'; cat part; printf '\r\n--b\r\nContent-Type: application/pkcs7-signature\r\nContent-Transfer-Encoding: base64\r\n\r\n'; base64 sig.der; printf '\r\n--b--\r\n'; } > m
  ok "we read our own $k" 0 "sig=good" $tool smime-open m
done
# OpenSSL cannot do X25519 here, neither way: at least we understand ourselves
$tool smime-encrypt x25519@x.ge < part > enc.der; { printf 'Content-Type: application/pkcs7-mime\r\nContent-Transfer-Encoding: base64\r\n\r\n'; base64 enc.der; } > m; ok "x25519 with ourselves" 0 "decrypted=1" $tool smime-open m
for k in rsa p256 p384; do
  $tool smime-encrypt $k@x.ge < part > enc.der; ok "we encrypt to $k" 0 "" openssl cms -decrypt -binary -inform DER -in enc.der -recip $k.crt -inkey $k.key -out dec; same "we encrypt to $k" dec part
done
# To strangers: CBC until they say that they read GCM
rm -rf data; $tool p12 mep256.p12 pw; ok "certificate alone" 0 "" $tool p12 rsa.crt ''
$tool smime-encrypt rsa@x.ge mep256@x.ge < part > enc.der; ok "CBC to a stranger" 0 "aes-256-cbc" openssl cms -cmsout -print -inform DER -in enc.der
ok "a stranger reads it" 0 "" openssl cms -decrypt -binary -inform DER -in enc.der -recip rsa.crt -inkey rsa.key -out dec; same "a stranger reads it" dec part
rm -rf data config; cp -r all data; cp -r allc config; $tool smime-sign rsa@x.ge < part > sig.der; rm -rf data config; $tool p12 mep256.p12 pw
{ from rsa; printf 'Content-Type: multipart/signed; protocol="application/pkcs7-signature"; boundary=b\r\n\r\n--b\r\n'; cat part; printf '\r\n--b\r\nContent-Type: application/pkcs7-signature\r\nContent-Transfer-Encoding: base64\r\n\r\n'; base64 sig.der; printf '\r\n--b--\r\n'; } > m
ok "learns the certificate from a signed letter" 0 "sig=good" $tool smime-open m
$tool smime-encrypt rsa@x.ge < part > enc.der; ok "GCM to who can read it" 0 "aes-256-gcm" openssl cms -cmsout -print -inform DER -in enc.der
ok "and OAEP" 0 "" openssl cms -decrypt -binary -inform DER -in enc.der -recip rsa.crt -inkey rsa.key -out dec; same "and OAEP" dec part

# ── Damage ───────────────────────────────────────────────────────
rm -rf data config; cp -r all data; cp -r allc config
openssl cms -encrypt -binary -aes-256-gcm -in part -outform DER -out enc.der me.crt; size=$(stat -c %s enc.der); leaks=0
for at in $(seq 0 5 $((size - 1))); do
  cp enc.der x; b=$(od -An -tu1 -j "$at" -N 1 x); printf "\\x$(printf %02x $((b ^ 1)))" | dd of=x bs=1 seek="$at" conv=notrunc 2>/dev/null
  { printf 'Content-Type: application/pkcs7-mime\r\nContent-Transfer-Encoding: base64\r\n\r\n'; base64 x; } > m
  $tool smime-open m > dec 2>/dev/null; [ -s dec ] && ! cmp -s dec part && leaks=$((leaks + 1))
done
[ $leaks = 0 ] && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED $leaks damaged messages gave text"; }
echo "$good good, $bad bad"; exit $((bad > 0))
