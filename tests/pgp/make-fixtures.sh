#!/usr/bin/env bash
# Writes tests/pgp/fix: keys and letters made by GnuPG, Sequoia and OpenSSL for the offline tests. Needs nix.
set -eu
unset out
fix=$(cd "$(dirname "$0")" && pwd)/fix; mkdir -p "$fix"
PATH=$(nix build --no-link --print-out-paths nixpkgs#gnupg nixpkgs#sequoia-sq nixpkgs#openssl | grep -v -- '-man$' | sed 's#$#/bin#' | tr '\n' ':')$PATH
t=$(mktemp -d); trap 'GNUPGHOME=$t/gpg gpgconf --kill all 2>/dev/null; rm -rf "$t"' EXIT
export HOME=$t GNUPGHOME=$t/gpg SEQUOIA_HOME=$t/sq; mkdir -m 700 "$t/gpg"; cd "$t"
echo "s2k-count 65536" > gpg/gpg-agent.conf # quick tests
gpg="gpg --batch --yes --quiet --trust-model always --pinentry-mode loopback --passphrase pw"
printf 'Content-Type: text/plain; charset=utf-8\r\n\r\nგამარჯობა, dear reader.\r\n' > part
enc() { printf 'From: %s\r\nContent-Type: multipart/encrypted; protocol="application/pgp-encrypted"; boundary=b\r\n\r\n--b\r\nContent-Type: application/pgp-encrypted\r\n\r\nVersion: 1\r\n\r\n--b\r\nContent-Type: application/octet-stream\r\n\r\n' "$1"; cat "$2"; printf '\r\n--b--\r\n'; }
sig() { printf 'From: %s\r\nContent-Type: multipart/signed; protocol="application/pgp-signature"; boundary=b\r\n\r\n--b\r\n' "$1"; cat part; printf '\r\n--b\r\nContent-Type: application/pgp-signature\r\n\r\n'; cat "$2"; printf '\r\n--b--\r\n'; }
$gpg --quick-generate-key 'Gia <gia@x.ge>' ed25519 cert,sign never
f=$(gpg --batch --with-colons -k gia@x.ge | awk -F: '/^fpr/{print $10; exit}'); $gpg --quick-add-key "$f" cv25519 encr never
$gpg --quick-generate-key 'Rusa <rusa@x.ge>' rsa2048 cert,sign,encr never
$gpg -a --export-secret-keys gia@x.ge > "$fix/gia.key"; $gpg -a --export rusa@x.ge > "$fix/rusa.pub"
$gpg -u rusa@x.ge -r gia@x.ge -s -e -a -o x part; enc rusa@x.ge x > "$fix/gpg-encrypted.eml"
$gpg -u rusa@x.ge -r gia@x.ge --compress-algo bzip2 --force-ocb -s -e -a -o x part; enc rusa@x.ge x > "$fix/gpg-ocb-bzip2.eml"
$gpg -u gia@x.ge -b -a -o x part; sig gia@x.ge x > "$fix/gpg-signed.eml"
# What must not count: a key of 1024 bits, a signature over SHA-1
$gpg --quick-generate-key 'Weak <weak@x.ge>' rsa1024 cert,sign never; $gpg -a --export weak@x.ge > "$fix/weak.pub"
$gpg -u weak@x.ge -b -a -o x part; sig weak@x.ge x > "$fix/gpg-weak.eml"
# and one of 1024 bits whose subkeys are sound: whoever breaks it can give it others
$gpg --quick-generate-key 'Short <short@x.ge>' rsa1024 cert never; f=$(gpg --batch --with-colons -k short@x.ge | awk -F: '/^fpr/{print $10; exit}'); $gpg --quick-add-key "$f" ed25519 sign never; $gpg --quick-add-key "$f" cv25519 encr never
$gpg -a --export short@x.ge > "$fix/weak-main.pub"; $gpg -u short@x.ge -b -a -o x part; sig short@x.ge x > "$fix/gpg-weak-main.eml"
$gpg --digest-algo SHA1 -u gia@x.ge -b -a -o x part; sig gia@x.ge x > "$fix/gpg-sha1.eml"
printf 'Hello\n- dash\nFrom me  \n' > clear; $gpg -u rusa@x.ge --clearsign -o x clear; { printf 'From: Rusa <rusa@x.ge>\r\n\r\n'; cat x; } > "$fix/gpg-clear.eml"
rev=$t/gpg/openpgp-revocs.d/$(gpg --batch --with-colons -k rusa@x.ge | awk -F: '/^fpr/{print $10; exit}').rev
sed 's/^:-----/-----/' "$rev" > r; $gpg --import r; $gpg -a --export rusa@x.ge > "$fix/rusa-revoked.pub"
rm -f "$fix/six.key"; sq key generate --own-key --profile rfc9580 --cipher-suite cv25519 --without-password --email six@x.ge --output "$fix/six.key" --rev-cert rev6 2>/dev/null
sq --overwrite encrypt --for-file "$fix/six.key" --signer-file "$fix/six.key" --output x part 2>/dev/null; enc six@x.ge x > "$fix/sq-v6.eml"
# A letter from six@ to old@, which old@ has passed on to somebody else as if it were meant for her: gpg and sq do not do
# that, but the same comes out when her certificate, new@, takes over the key that opens it
for k in old new; do sq key generate --own-key --cipher-suite cv25519 --profile rfc4880 --without-password $([ $k = new ] && echo --cannot-encrypt) --email $k@x.ge --output $k.key --rev-cert rev-$k 2>/dev/null; sq key import $k.key 2>/dev/null; done
opens=$(sq inspect old.key 2>/dev/null | awk '/Subkey:/{s=$2} /Key flags:.*encryption/{print s; exit}')
sq key subkey bind --cert-file new.key --key "$opens" --output "$fix/passed-on.key" 2>/dev/null
sq --overwrite encrypt --for-file old.key --signer-file "$fix/six.key" --output x part 2>/dev/null; enc six@x.ge x > "$fix/passed-on.eml"
cat > ext <<'X'
[ca]
basicConstraints=critical,CA:TRUE
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
[leaf]
basicConstraints=critical,CA:FALSE
extendedKeyUsage=emailProtection
subjectKeyIdentifier=hash
authorityKeyIdentifier=keyid
subjectAltName=email:${ENV::MAIL}
X
export MAIL=x@x
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout ca.key -out "$fix/ca.crt" -days 36500 -subj "/CN=Test Root" -config <(printf '[req]\ndistinguished_name=d\n[d]\n'; cat ext) -extensions ca 2>/dev/null
for k in lia:RSA:rsa_keygen_bits:2048 eka:EC:ec_paramgen_curve:P-256; do
  n=${k%%:*}; k=${k#*:}; export MAIL=$n@x.ge
  openssl genpkey -algorithm "${k%%:*}" -pkeyopt "${k#*:}" -out $n.key 2>/dev/null; openssl req -new -key $n.key -out $n.csr -subj "/CN=${n^}"
  openssl x509 -req -in $n.csr -CA "$fix/ca.crt" -CAkey ca.key -out $n.crt -days 36000 -extfile ext -extensions leaf 2>/dev/null
done
openssl pkcs12 -export -inkey lia.key -in lia.crt -certfile "$fix/ca.crt" -passout pass:pw -out "$fix/lia.p12"
openssl pkcs12 -export -inkey eka.key -in eka.crt -passout pass:pw -legacy -certpbe PBE-SHA1-3DES -keypbe PBE-SHA1-3DES -macalg sha1 -out "$fix/eka.p12"
mail() { printf 'From: %s@x.ge\r\n' "$1"; cat; }
openssl cms -sign -binary -signer eka.crt -inkey eka.key -in part | mail eka > "$fix/cms-signed.eml"
openssl cms -sign -md sha1 -binary -signer eka.crt -inkey eka.key -in part | mail eka > "$fix/cms-sha1.eml"
# As if it were 2020, long before the certificate began
gcc -std=gnu23 -shared -fPIC -o clock.so "$fix/../../gate/clock.c"
GATE_NOW=1577836800 LD_PRELOAD=$PWD/clock.so openssl cms -sign -binary -signer eka.crt -inkey eka.key -in part | mail eka > "$fix/cms-early.eml"
openssl cms -sign -binary -nodetach -stream -signer eka.crt -inkey eka.key -in part | mail eka > "$fix/cms-opaque.eml"
openssl cms -encrypt -binary -aes256 -in part lia.crt | mail eka > "$fix/cms-rsa-cbc.eml"
openssl cms -encrypt -binary -aes-256-gcm -in part -recip lia.crt -keyopt rsa_padding_mode:oaep -keyopt rsa_oaep_md:sha256 | mail eka > "$fix/cms-oaep-gcm.eml"
openssl cms -sign -binary -signer eka.crt -inkey eka.key -in part | openssl cms -encrypt -binary -aes-128-gcm -recip eka.crt | mail eka > "$fix/cms-ecdh-signed.eml"
# A certificate with a key of 2047 bits, which looks as long as one of 2048: 256 bytes
export MAIL=short@x.ge; openssl req -x509 -newkey rsa:2047 -nodes -keyout short.key -out "$fix/short.crt" -days 36000 -subj "/CN=Short" -config <(printf '[req]\ndistinguished_name=d\n[d]\n'; cat ext) -extensions leaf 2>/dev/null
openssl cms -sign -binary -signer "$fix/short.crt" -inkey short.key -in part | mail short > "$fix/cms-short.eml"
cp part "$fix/part"; ls -l "$fix"
