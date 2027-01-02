#!/usr/bin/env bash
# OpenPGP both ways with GnuPG, Sequoia and rPGP, in throw-away homes.
#   tests/pgp/interop.sh BUILD_DIR     (needs nix; SAN=1 for the sanitizers)
set -u
unset out # nix develop exports it
root=$(cd "$(dirname "$0")/../.." && pwd); build=${1:-$root/build}; mkdir -p "$build"
PATH=$(nix build --no-link --print-out-paths nixpkgs#gnupg nixpkgs#sequoia-sq nixpkgs#rsop | grep -v -- '-man$' | sed 's#$#/bin#' | tr '\n' ':')$PATH
for x in gpg gpgconf sq rsop; do command -v $x >/dev/null || { echo "FAILED $x is missing"; exit 1; }; done # without one of them less would be looked at
tool=$build/pgp-tool
san=; [ -n "${SAN:-}" ] && san="-fsanitize=address,undefined"
(cd "$root" && gcc -std=gnu23 -O2 -g $san -Isrc -o "$tool" tests/pgp/tool.c src/pim/{pgp,smime,mime}*.c src/mail/{parts,plain}.c src/pim/charset.c src/draw/inflate.c src/base/base.c src/crypto/*.c -lm -lpthread) || exit 1
t=$(mktemp -d); trap 'GNUPGHOME=$t/gpg gpgconf --kill all 2>/dev/null; rm -rf "$t"' EXIT
export HOME=$t/home XDG_DATA_HOME=$t/data XDG_CONFIG_HOME=$t/config XDG_CACHE_HOME=$t/cache GNUPGHOME=$t/gpg SEQUOIA_HOME=$t/sq
mkdir -p "$HOME" "$GNUPGHOME"; chmod 700 "$GNUPGHOME"
gpg="gpg --batch --yes --quiet --no-auto-check-trustdb --trust-model always --pinentry-mode loopback --passphrase pw"
good=0; bad=0
ok() { # what, expected exit code, expected text in the output, command...
  local what=$1 want=$2 text=$3 said=$t/said; shift 3
  "$@" >"$said" 2>&1 </dev/null; local got=$?
  [ "$want" = fail ] && { [ $got -ne 0 ] && got=fail; }
  if [ "$got" = "$want" ] && { [ -z "$text" ] || grep -aqF -- "$text" "$said"; }; then good=$((good + 1)); else bad=$((bad + 1)); echo "FAILED $what ($got): $(tail -c 300 "$said")" | head -5; fi
}
part=$t/part; { printf 'Content-Type: text/plain; charset=utf-8\r\n\r\nგამარჯობა, dear reader.  \r\n- a dash\r\nFrom here\r\n'; } > "$part"
{ printf 'Content-Type: text/plain\r\n\r\n'; head -c 700000 /dev/urandom | base64; } > "$t/big"
crypt_mail() { printf 'From: %s\r\nContent-Type: multipart/encrypted; protocol="application/pgp-encrypted"; boundary=b\r\n\r\n--b\r\nContent-Type: application/pgp-encrypted\r\n\r\nVersion: 1\r\n\r\n--b\r\nContent-Type: application/octet-stream\r\n\r\n' "$1"; cat "$2"; printf '\r\n--b--\r\n'; }
sign_mail() { printf 'From: %s\r\nContent-Type: multipart/signed; protocol="application/pgp-signature"; micalg=pgp-sha256; boundary=b\r\n\r\n--b\r\n' "$1"; cat "$2"; printf '\r\n--b\r\nContent-Type: application/pgp-signature\r\n\r\n'; cat "$3"; printf '\r\n--b--\r\n'; }

# ── Our key goes out ─────────────────────────────────────────────
ok "generate" 0 "" $tool generate "Nino Beridze" nino@x.ge secret
fpr=$($tool keys | head -1 | cut -d' ' -f1)
$tool export nino@x.ge > "$t/nino.pub"; $tool export nino@x.ge secret > "$t/nino.key"
ok "gpg imports ours" 0 "" $gpg --import "$t/nino.pub"
ok "gpg reads flags" 0 "nino@x.ge" gpg --list-keys "$fpr"
ok "sq likes our key" 0 "Nino" sq inspect "$t/nino.key"
ok "sq lints ours" 0 "" sq cert lint --cert-file "$t/nino.pub"
export GNUPGHOME=$t/gpg2; mkdir -m 700 "$GNUPGHOME"
ok "gpg takes our secret key" 0 "" gpg --batch --quiet --pinentry-mode loopback --passphrase secret --import "$t/nino.key"
ok "gpg signs with our key" 0 "BEGIN PGP" gpg --batch --quiet --trust-model always --pinentry-mode loopback --passphrase secret -a --detach-sign -o - "$part"
gpgconf --kill all; export GNUPGHOME=$t/gpg

# ── Their keys come in: every kind we claim ──────────────────────
i=0
for kind in "ed25519/cert,sign cv25519/encr" "rsa2048/cert,sign rsa2048/encr" "rsa4096/cert,sign rsa3072/encr" "nistp256/cert,sign nistp256/encr" "nistp384/cert,sign nistp384/encr"; do
  i=$((i + 1)); who=gpg$i@x.ge; set -- $kind
  $gpg --quick-generate-key "Gpg $i <$who>" "$(echo ${1%%/*} | sed s/^$//)" "${1##*/}" never 2>/dev/null || echo "gpg cannot make $kind"
  f=$(gpg --batch --with-colons --list-keys "$who" | awk -F: '/^fpr/{print $10; exit}')
  $gpg --quick-add-key "$f" "${2%%/*}" "${2##*/}" never || echo "gpg cannot add $2"
  $gpg -a --export "$who" > "$t/$i.pub"; $gpg -a --export-secret-keys "$who" > "$t/$i.key"
  ok "import $kind" 0 "" $tool import "$t/$i.pub"
  ok "listed $kind" 0 "$f Gpg $i <$who> +encrypts" $tool keys
  # gpg signs, we check
  $gpg -u "$who" -a --detach-sign -o "$t/sig" "$part"; sign_mail "$who" "$part" "$t/sig" > "$t/m"
  ok "gpg signs $kind" 0 "sig=good" $tool open "$t/m"
  $gpg -u "$who" --digest-algo SHA512 --textmode -a --detach-sign -o "$t/sig" "$part"; sign_mail "$who" "$part" "$t/sig" > "$t/m"
  ok "gpg signs as text $kind" 0 "sig=good" $tool open "$t/m"
  sed s/dear/evil/ "$t/m" > "$t/m2"; ok "changed text $kind" 1 "sig=bad" $tool open "$t/m2"
  sed "s/^From: .*/From: boss@x.ge\r/" "$t/m" > "$t/m2"; ok "wrong sender $kind" 1 "sig=untrusted" $tool open "$t/m2"
  $gpg -u "$who" --clearsign -o "$t/clear" "$part"; { printf 'From: %s\r\n\r\n' "$who"; cat "$t/clear"; } > "$t/m"
  ok "clearsign $kind" 0 "sig=good" $tool open "$t/m"
  # gpg encrypts to us and signs
  $gpg -u "$who" -r nino@x.ge -a -s -e -o "$t/enc" "$part"; crypt_mail "$who" "$t/enc" > "$t/m"
  ok "gpg to us $kind" 0 "encrypted=1 decrypted=1 sig=good" $tool open "$t/m" secret
  ok "asks for the passphrase" 1 "Enter the passphrase for Nino" $tool open "$t/m"
  ok "wrong passphrase" 1 "not the right passphrase" $tool open "$t/m" nonsense
  $tool open "$t/m" secret 2>/dev/null | cmp -s - "$part" && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED plaintext $kind"; }
  # we encrypt to gpg and sign
  $tool encrypt nino@x.ge secret "$who" < "$part" > "$t/enc"
  ok "we to gpg $kind" 0 "GOODSIG" $gpg --status-fd 1 -o "$t/dec" -d "$t/enc"
  cmp -s "$t/dec" "$part" && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED our plaintext $kind"; }
  # their secret key in our hands
  ok "import secret $kind" 0 "" $tool import "$t/$i.key"
  $tool sign "$who" pw < "$part" > "$t/sig"; ok "we sign $kind" 0 "GOODSIG" $gpg --status-fd 1 --verify "$t/sig" "$part"
  $gpg -r "$who" -a -e -o "$t/enc" "$part"; crypt_mail "$who" "$t/enc" > "$t/m"
  ok "we decrypt with $kind" 0 "decrypted=1" $tool open "$t/m" pw
done

# ── Shapes of messages ───────────────────────────────────────────
for z in none zip zlib bzip2; do
  $gpg -u gpg1@x.ge -r nino@x.ge --compress-algo $z -a -s -e -o "$t/enc" "$t/big"; crypt_mail gpg1@x.ge "$t/enc" > "$t/m"
  ok "compressed $z" 0 "sig=good" $tool open "$t/m" secret
  $tool open "$t/m" secret 2>/dev/null | cmp -s - "$t/big" && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED big $z"; }
done
for c in AES AES192 AES256; do
  $gpg -r nino@x.ge --personal-cipher-preferences $c --cipher-algo $c -a -e -o "$t/enc" "$part"; crypt_mail gpg1@x.ge "$t/enc" > "$t/m"
  ok "cipher $c" 0 "decrypted=1" $tool open "$t/m" secret
done
$gpg -r nino@x.ge --throw-keyids -a -e -o "$t/enc" "$part"; crypt_mail a@b "$t/enc" > "$t/m"; ok "hidden recipient" 0 "decrypted=1" $tool open "$t/m" secret
$gpg -c -a -o "$t/enc" "$part"; crypt_mail a@b "$t/enc" > "$t/m"; ok "passphrase message" 0 "decrypted=1" $tool open "$t/m" pw
$gpg --force-ocb -r gpg1@x.ge -a -e -o "$t/enc" "$t/big"; crypt_mail a@b "$t/enc" > "$t/m"; ok "GnuPG's OCB packet" 0 "decrypted=1" $tool open "$t/m" pw
$gpg --rfc2440 --allow-old-cipher-algos --disable-mdc --cipher-algo AES -r nino@x.ge -a -e -o "$t/enc" "$part" 2>/dev/null; crypt_mail a@b "$t/enc" > "$t/m"
ok "opens inline" 0 "decrypted=1" bash -c "$gpg -r nino@x.ge -a -e -o '$t/enc' '$part'; { printf 'From: a@b\r\n\r\nHi\r\n'; cat '$t/enc'; } > '$t/m3'; $tool open '$t/m3' secret"

# ── Damage: every changed byte must be noticed ───────────────────
$tool delete "$fpr"; $tool import "$t/nino.key"
$gpg -r nino@x.ge -z 0 -e -o "$t/raw" "$part"
size=$(stat -c %s "$t/raw"); leaks=0; opened=0
for at in $(seq 0 7 $((size - 1))); do
  cp "$t/raw" "$t/x.pgp"; b=$(od -An -tu1 -j "$at" -N 1 "$t/x.pgp"); printf "\\x$(printf %02x $((b ^ 1)))" | dd of="$t/x.pgp" bs=1 seek="$at" conv=notrunc 2>/dev/null
  { printf 'From: a@b\r\nContent-Type: application/octet-stream; name=x.pgp\r\nContent-Transfer-Encoding: base64\r\n\r\n'; base64 "$t/x.pgp"; } > "$t/m"
  said=$($tool open "$t/m" secret 2>/dev/null) && opened=$((opened + 1)); [ -n "$said" ] && ! cmp -s <($tool open "$t/m" secret 2>/dev/null) "$part" && leaks=$((leaks + 1))
done
[ $leaks = 0 ] && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED $leaks damaged messages gave text"; }
echo "damaged and still opened with the right text: $opened of $((size / 7 + 1))"

# ── Expiry and revocation ────────────────────────────────────────
$gpg --faked-system-time 20200101T000000 --quick-generate-key "Old <old@x.ge>" ed25519 sign 2020-06-01 2>/dev/null
$gpg --faked-system-time 20200201T000000 -u old@x.ge -a --detach-sign -o "$t/s1" "$part"
$gpg --faked-system-time 20210201T000000 --ignore-time-conflict -u old@x.ge -a --detach-sign -o "$t/s2" "$part" 2>/dev/null
$gpg -a --export old@x.ge > "$t/old.pub"; sign_mail old@x.ge "$part" "$t/s1" > "$t/m"
ok "unknown key" 1 "sig=unknown-key" $tool open "$t/m"
$tool import "$t/old.pub"; ok "signed before it expired" 0 "sig=good" $tool open "$t/m"
ok "old key is listed as expired" 0 "Old <old@x.ge> +expired" $tool keys
ok "no encrypting to an expired key" 1 "has expired" $tool encrypt - "" old@x.ge
f=$(gpg --batch --with-colons --list-keys gpg1@x.ge | awk -F: '/^fpr/{print $10; exit}')
$gpg -u gpg1@x.ge -a --detach-sign -o "$t/sig" "$part"; sign_mail gpg1@x.ge "$part" "$t/sig" > "$t/m"
sed 's/^:-----/-----/' "$GNUPGHOME/openpgp-revocs.d/$f.rev" > "$t/rev"; $gpg --import "$t/rev"; $gpg -a --export gpg1@x.ge > "$t/1.pub"
$tool import "$t/1.pub"; ok "revoked key" 1 "sig=untrusted" $tool open "$t/m"
ok "no encrypting to a revoked key" 1 "cannot be used" $tool encrypt - "" gpg1@x.ge

# ── Sequoia, both generations of keys ────────────────────────────
for profile in rfc4880 rfc9580; do
  for suite in cv25519 rsa3k; do
    who=$suite-$profile@x.ge
    sq --overwrite key generate --own-key --profile $profile --cipher-suite $suite --without-password --name "Sq" --email "$who" --output "$t/sq.key" --rev-cert "$t/sq.rev" 2>/dev/null ||
      sq --overwrite key generate --shared-key --profile $profile --cipher-suite $suite --without-password --email "$who" --output "$t/sq.key" --rev-cert "$t/sq.rev" >/dev/null 2>"$t/log" || { echo "sq cannot make $suite $profile: $(head -2 "$t/log")"; continue; }
    sq --overwrite key delete --cert-file "$t/sq.key" --output "$t/sq.pub" 2>/dev/null
    ok "import sq $who" 0 "" $tool import "$t/sq.pub"
    ok "listed sq $who" 0 "$who> +encrypts" $tool keys
    sq --overwrite sign --signer-file "$t/sq.key" --signature-file="$t/sig" "$part" 2>/dev/null; sign_mail "$who" "$part" "$t/sig" > "$t/m"
    ok "sq signs $who" 0 "sig=good" $tool open "$t/m"
    sq --overwrite encrypt --for-file "$t/nino.pub" --signer-file "$t/sq.key" --output "$t/enc" "$t/big" 2>/dev/null; crypt_mail "$who" "$t/enc" > "$t/m"
    ok "sq to us $who" 0 "decrypted=1 sig=good" $tool open "$t/m" secret
    $tool encrypt nino@x.ge secret "$who" < "$t/big" > "$t/enc"
    ok "we to sq $who" 0 "" sq --overwrite decrypt --recipient-file "$t/sq.key" --signer-file "$t/nino.pub" --output "$t/dec" "$t/enc"
    cmp -s "$t/dec" "$t/big" && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED our plaintext in sq $who"; }
    ok "import sq secret $who" 0 "" $tool import "$t/sq.key"
    $tool sign "$who" "" < "$part" > "$t/sig"; ok "we sign with $who" 0 "" sq verify --signer-file "$t/sq.pub" --signature-file "$t/sig" "$part"
    sq --overwrite encrypt --for-file "$t/sq.pub" --without-signature --output "$t/enc" "$part" 2>/dev/null; crypt_mail "$who" "$t/enc" > "$t/m"
    ok "we decrypt with $who" 0 "decrypted=1" $tool open "$t/m"
    printf pw > "$t/pw"
    if sq --overwrite key password --cert-file "$t/sq.key" --new-password-file "$t/pw" --output "$t/sq2.key" 2>/dev/null; then
      $tool delete "$($tool keys | grep -F "$who" | cut -d' ' -f1)"; ok "import locked $who" 0 "" $tool import "$t/sq2.key"
      ok "locked key needs it" 1 "Enter the passphrase" $tool open "$t/m"
      ok "locked key opens" 0 "decrypted=1" $tool open "$t/m" "$(cat "$t/pw")"
    else echo "sq cannot lock $who"; fi
  done
done

# ── rPGP: messages locked with a passphrase in the new way, and its keys ─
printf pw > "$t/pw"
for profile in rfc4880 rfc9580; do
  rsop encrypt --profile $profile --with-password="$t/pw" < "$part" > "$t/enc"; crypt_mail a@b "$t/enc" > "$t/m"
  ok "rsop passphrase $profile" 0 "decrypted=1" $tool open "$t/m" pw; ok "rsop wrong passphrase $profile" 1 "not the right passphrase" $tool open "$t/m" px
done
for profile in default performance; do
  who=$profile@x.ge; rsop generate-key --profile $profile --with-key-password="$t/pw" "Rs <$who>" > "$t/rs.key"; rsop extract-cert < "$t/rs.key" > "$t/rs.pub"
  ok "import rsop $profile" 0 "" $tool import "$t/rs.key"
  rsop encrypt "$t/rs.pub" --sign-with="$t/rs.key" --with-key-password="$t/pw" < "$part" > "$t/enc"; crypt_mail $who "$t/enc" > "$t/m"
  ok "rsop to us $profile" 0 "decrypted=1 sig=good" $tool open "$t/m" pw
  $tool encrypt $who pw $who < "$part" > "$t/enc"
  rsop decrypt --with-key-password="$t/pw" --verify-with="$t/rs.pub" --verifications-out="$t/ver" "$t/rs.key" < "$t/enc" > "$t/dec"
  cmp -s "$t/dec" "$part" && [ -s "$t/ver" ] && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED we to rsop $profile"; }
  rm -f "$t/ver"
done

# ── Changed keys, as the others see them ─────────────────────────
export GNUPGHOME=$t/gpg3; mkdir -m 700 "$GNUPGHOME"
$tool generate "Lado" lado@x.ge one; f=$($tool keys | grep lado@x.ge | cut -d' ' -f1)
$tool revcert $f > "$t/lado.rev"; $tool export $f > "$t/lado0.pub"
ok "new expiry" 0 "" $tool expire $f 100 one; ok "new passphrase" 0 "" $tool passwd $f one two; ok "new address" 0 "" $tool address $f "" lado@work.example two
$tool export $f > "$t/lado.pub"; $tool export $f secret > "$t/lado.key"
ok "gpg takes the changed key" 0 "" gpg --batch --quiet --pinentry-mode loopback --passphrase two --import "$t/lado.key"
ok "gpg sees the address" 0 "<lado@work.example>" gpg --batch -k $f
days=$(( ($(gpg --batch --with-colons -k $f | awk -F: '/^pub/{print $7}') - $(date +%s)) / 86400 )); sub=$(gpg --batch --with-colons -k $f | awk -F: '/^sub/{print $7}')
[ $days = 99 ] && [ -n "$sub" ] && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED gpg sees $days days, subkey until $sub"; }
ok "gpg signs with the new passphrase" 0 "BEGIN PGP" gpg --batch --quiet --trust-model always --pinentry-mode loopback --passphrase two -u lado@work.example -a -b -o - "$part"
ok "sq reads the changed key" 0 "lado@work.example" sq inspect "$t/lado.pub"
ok "gpg takes our revocation certificate" 0 "" gpg --batch --quiet --import "$t/lado.rev"
ok "and sees it revoked" 0 "pub:r:" gpg --batch --with-colons -k $f
ok "revoke with a reason" 0 "" $tool revoke $f 1 two; $tool export $f > "$t/lado.pub"
ok "sq sees it revoked" 0 "newer key" bash -c "sq inspect '$t/lado.pub' | grep -i -m1 -o 'newer key' "
gpgconf --kill all
# A key made by the others for version 6, locked anew by us with Argon2id
rsop generate-key --profile performance "Six <v6@x.ge>" > "$t/v6.key"; rsop extract-cert < "$t/v6.key" > "$t/v6.pub"; $tool import "$t/v6.key"; f=$($tool keys | grep v6@x.ge | cut -d' ' -f1)
$tool passwd $f "" pw; ok "expiry of v6" 0 "" $tool expire $f 50 pw; $tool export $f secret > "$t/v6b.key"; $tool export $f > "$t/v6b.pub"
rsop encrypt "$t/v6b.pub" < "$part" > "$t/enc"; rsop decrypt --with-key-password="$t/pw" "$t/v6b.key" < "$t/enc" | cmp -s - "$part" && good=$((good + 1)) || { bad=$((bad + 1)); echo "FAILED rsop opens our lock"; }
ok "sq opens our lock" 0 "" sq --overwrite decrypt --recipient-file "$t/v6b.key" --password-file "$t/pw" --output "$t/dec" "$t/enc"
ok "sq sees the expiry" 0 "xpir" sq inspect "$t/v6b.pub"

# ── Autocrypt: letters written by Thunderbird and Delta Chat (its test data), and gpg reads our field ─
delta=$(nix build --no-link --print-out-paths nixpkgs#libdeltachat.src)/test-data/message
seen() { # file, address, whether it asks for encryption
  $tool seen "$delta/$1"; ok "Autocrypt in $1" 0 "prefers=$3 accepted=0" $tool peer "$2"
}
for f in thunderbird_with_autocrypt text_from_alice_encrypted; do
  who=$(sed -n 's/\r$//; /^From:/{s/.*<\([^>]*\)>.*/\1/; s/^From: *//; p; q}' "$delta/$f.eml")
  seen $f.eml "$who" "$(grep -c "prefer-encrypt=mutual" "$delta/$f.eml" | sed 's/[2-9]/1/')"
done
# This one has two valid fields, which counts as none; with the first alone it counts
rm -rf "$XDG_DATA_HOME/fosta/tool-peers"; f=$delta/thunderbird_with_multiple_autocrypts.eml; $tool seen "$f"; ok "two fields" 1 "" $tool peer alice@example.org
awk '/^[A-Za-z]/{skip = /^Autocrypt:/ && n++} !skip' "$f" > "$t/m"; $tool seen "$t/m"; ok "one of them" 0 "accepted=0" $tool peer alice@example.org
ok "no field from a revoked key" 1 "no key" $tool field lado@work.example
$tool generate "Mzia" mzia@x.ge pw; $tool field mzia@x.ge | sed '1d; s/^ //' | tr -d '\r\n' | base64 -d > "$t/mzia.bin"; export GNUPGHOME=$t/gpg4; mkdir -m 700 "$GNUPGHOME"
ok "gpg reads the key in our field" 0 "" gpg --batch --quiet --import "$t/mzia.bin"; ok "and can encrypt to it" 0 "BEGIN PGP" gpg --batch --quiet --trust-model always -r mzia@x.ge -a -e -o - "$part"
# The setup message, as section 4.4 of Autocrypt describes it
code=1742-0185-6197-1303-7016-8412-3581-4441-0597
gpg --batch --quiet --pinentry-mode loopback --passphrase '' --quick-generate-key "Handed <handed@x.ge>" ed25519 sign never; f=$(gpg --batch --with-colons -k handed@x.ge | awk -F: '/^fpr/{print $10; exit}')
gpg --batch --quiet --pinentry-mode loopback --passphrase '' --quick-add-key $f cv25519 encr never
gpg --batch --quiet -a --export-secret-keys $f | sed 's/^$/Autocrypt-Prefer-Encrypt: mutual\n/;' | awk '/^Autocrypt/&&n++{next}1' > "$t/handed.key"
gpg --batch --yes --quiet --pinentry-mode loopback --passphrase $code --cipher-algo AES --s2k-digest-algo SHA256 -a -c -o "$t/handed.enc" "$t/handed.key"
{ printf 'From: me@x.ge\r\nTo: me@x.ge\r\nAutocrypt-Setup-Message: v1\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nHello\r\n--b\r\nContent-Type: application/autocrypt-setup\r\nContent-Disposition: attachment; filename="autocrypt-setup-message.html"\r\n\r\n<html><body><p>Open me</p><pre>\n'
  sed 's/^$/Passphrase-Format: numeric9x4\nPassphrase-Begin: 17\n/; ' "$t/handed.enc" | awk '/^Passphrase-Format/&&n++{next}1'; printf '</pre></body></html>\r\n--b--\r\n'; } > "$t/m"
ok "wrong setup code" 1 "does not open" $tool setup "$t/m" "${code/1742/1743}"; ok "half a setup code" 1 "36 digits" $tool setup "$t/m" 1742-0185
ok "setup message" 0 "" $tool setup "$t/m" "${code//-/ }"; ok "the key is ours" 0 "Handed <handed@x.ge> +secret +encrypts" $tool keys
gpgconf --kill all
[ $((good + bad)) = 194 ] || { echo "FAILED $((good + bad)) checks, and there are 194: something was left out"; bad=$((bad + 1)); }
echo "$good good, $bad bad"; exit $((bad > 0))
