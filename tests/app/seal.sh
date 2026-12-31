#!/usr/bin/env bash
# Signed and encrypted letters in the whole program, without a screen: letters from somebody else
# come in through mail_import and must show what they are; letters written here go out and are opened
# again. tests/app/seal.sh [program]; KEEP=dir keeps the pictures. Needs openssl for the certificates.
here=$(cd "$(dirname "$0")" && pwd); root=$(cd "$here/../.." && pwd)
program=$(realpath "${1:-$root/build/fosta}")
t=$(mktemp -d); [ -n "$KEEP" ] && { mkdir -p "$KEEP"; shots=$(realpath "$KEEP"); } || shots=$t
trap 'rm -rf "$t"' EXIT
unset out WAYLAND_DISPLAY DISPLAY DBUS_SESSION_BUS_ADDRESS HYPRLAND_INSTANCE_SIGNATURE NIX_SSL_CERT_FILE
export FOSTA_PATIENCE=${FOSTA_PATIENCE:-10} # seconds that a script waits for what it expects: a passphrase takes its time, with a sanitizer or on a busy machine
export FOSTA_HOME_OK=1 SSL_CERT_FILE=$t/ca.crt HOME=$t TZ=Asia/Tbilisi
(cd "$root" && gcc -std=gnu23 -O2 -w -DREAL_SECRETS -Isrc -o "$t/tool" tests/pgp/tool.c src/pim/{pgp,smime,mime}*.c src/mail/{parts,plain}.c src/pim/charset.c src/draw/image*.c src/draw/inflate.c src/base/{base,loop}.c src/sys/*.c src/crypto/*.c -lm -lpthread) || exit 1
home() { export XDG_DATA_HOME=$t/$1/data XDG_CONFIG_HOME=$t/$1/config XDG_CACHE_HOME=$t/$1/cache XDG_RUNTIME_DIR=$t/$1/run; mkdir -p "$XDG_RUNTIME_DIR"; chmod 700 "$XDG_RUNTIME_DIR"; }
tool() { "$t/tool" "$@"; }

# ── Two people: Mariam, whose program this is, and Nino ──────────
me=mariam@kobalia.example; work=mariam@kvali.example; nino=nino.beridze@post.example; boss=boss@post.example
cat >"$t/ext" <<X
[ca]
basicConstraints=critical,CA:TRUE
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
[leaf]
basicConstraints=critical,CA:FALSE
extendedKeyUsage=emailProtection
subjectKeyIdentifier=hash
authorityKeyIdentifier=keyid
subjectAltName=email:\${ENV::MAIL}
X
cd "$t" || exit 1
export MAIL=x@x
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout ca.key -out ca.crt -days 3650 -subj "/CN=Test Root" -config <(printf '[req]\ndistinguished_name=d\n[d]\n'; cat ext) -extensions ca 2>/dev/null || { echo "no openssl"; exit 1; }
p12() { # name, address, common name
  export MAIL=$2; openssl genpkey -algorithm rsa -pkeyopt rsa_keygen_bits:2048 -out "$1.key" 2>/dev/null; openssl req -new -key "$1.key" -out "$1.csr" -subj "/CN=$3"
  openssl x509 -req -in "$1.csr" -CA ca.crt -CAkey ca.key -out "$1.crt" -days 300 -extfile ext -extensions leaf 2>/dev/null
  openssl pkcs12 -export -inkey "$1.key" -in "$1.crt" -passout pass:pw -out "$1.p12"
}
p12 levan levan@post.example "Levan"; p12 me $me "Mariam Kobalia"
home nino; tool generate "Nino Beridze" $nino ""; tool export $nino >nino.pub; tool generate "Boss" $boss ""; tool export $boss >boss.pub; tool generate "Zaza" zaza@post.example ""; tool p12 levan.p12 pw
home mine; tool generate "Mariam Kobalia" $me "open sesame"; tool export $me >me.pub; tool import nino.pub; tool generate "Mariam at work" $work ""; tool export $work >work.pub; tool p12 me.p12 pw; tool p12 levan.crt ""
home nino; tool import me.pub; tool import work.pub; tool p12 me.crt ""

# ── What Nino writes ─────────────────────────────────────────────
mail() { # from, subject, text
  printf 'From: %s\r\nTo: Mariam Kobalia <%s>\r\nSubject: %s\r\nDate: %s\r\nMessage-ID: <%s@post.example>\r\nMIME-Version: 1.0\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n%s\r\n' "$1" $me "$2" "$(date -R)" "$RANDOM$RANDOM" "$3"
}
N="Nino Beridze <$nino>"; L="Levan <levan@post.example>"
mail "$N" "Seal one signed" "Text of the signed letter" | tool letter pgp s $nino "" $me >1.eml
sed 's/Text of the signed/Text of the forged/; s/Seal one signed/Seal two tampered/' 1.eml >2.eml
sed "s/^From: .*/From: Boss <$boss>\r/; s/Seal one signed/Seal three borrowed/" 1.eml >3.eml
mail "$N" "Seal four closed" "Text of the closed letter" | tool letter pgp se $nino "" $me >4.eml
mail "$N" "Seal five other" "Text for work" | tool letter pgp se $nino "" $work | sed "s/^To: .*/To: $work\r/" >5.eml
mail "$N" "Seal six stranger" "Text for somebody else" | tool letter pgp e $nino "" $nino >6.eml
mail "Boss <$boss>" "Seal seven unconfirmed" "Text of the boss" | tool letter pgp s $boss "" $me >7.eml # brings its key along (Autocrypt)
mail "$L" "Seal eight certified" "Text of Levan" | tool letter smime s levan@post.example "" $me >8.eml
sed 's/Text of Levan/Text of nobody/; s/Seal eight certified/Seal nine tampered/' 8.eml >9.eml
mail "$L" "Seal ten sealed" "Text sealed by Levan" | tool letter smime se levan@post.example "" $me >10.eml
mail "$N" "Seal eleven broken" "Text that was broken" | tool letter pgp se $nino "" $work | sed '/BEGIN PGP/,/END PGP/{/^[A-Za-z0-9+\/]\{64\}\r*$/{x;s/^/x/;/^x\{6\}$/{x;s/^..../AAAA/;x};x}}' >11.eml
{ printf 'From: %s\r\nTo: %s\r\nSubject: Seal twelve inline\r\nDate: %s\r\nContent-Type: text/plain\r\n\r\nUnsigned words before\r\n' "$N" $work "$(date -R)"; printf 'Text put inline\r\n' | tool encrypt $nino "" $work; } >12.eml

mail "Zaza <zaza@post.example>" "Seal thirteen unknown" "Text of Zaza" | tool letter pgp s zaza@post.example "" $me | sed '/^Autocrypt:/,/^[^ \t]/{/^Autocrypt:/d;/^[ \t]/d}' >13.eml
# Something was put around the encrypted part: a list its footer, Exchange an empty text, a gateway or the sender a signature
split_letter() { # FILE: head.txt gets its headers without those of the content, part.txt the content with its own
  tr -d '\r' <"$1" | awk 'body {print > "part.txt"; next} /^$/ {body = 1; print "" > "part.txt"; next} /^[^ \t]/ {own = tolower($0) ~ /^content-/} {print > (own ? "part.txt" : "head.txt")}'
}
wrap() { # SUBJECT FOOTER: multipart/mixed around the letter on stdin
  cat >whole.txt; split_letter whole.txt
  { cat head.txt; printf 'Content-Type: multipart/mixed; boundary=wrap\n\n--wrap\nContent-Type: text/plain\n\n\n--wrap\n'; cat part.txt; printf '\n--wrap\nContent-Type: text/plain\n\n%s\n--wrap--\n' "$1"; } | sed 's/$/\r/'
}
mail "$N" "Seal fourteen listed" "See https://inside.example/listed" | tool letter pgp se $nino "" $work | wrap "Sent through the list, see https://outside.example/list" >14.eml
mail "$N" "Seal fifteen around" "See https://inside.example/around" | tool letter pgp e $nino "" $work >whole.txt; split_letter whole.txt; cat head.txt part.txt | sed 's/$/\r/' | tool letter pgp s $nino "" $work >15.eml
mail "$N" "Seal sixteen foreign" "Text for somebody else" | tool letter pgp e $nino "" $nino | wrap "Minutes at https://outside.example/minutes" >16.eml
mail "$L" "Seal seventeen gateway" "See https://inside.example/gateway" | tool letter smime se levan@post.example "" $me | wrap "Scanned, see https://outside.example/scan" >17.eml
sed "s/^From: .*/From: Boss <$boss>\r/; s/Seal fourteen listed/Seal eighteen borrowed/" 14.eml >18.eml
# In the clear, but with an encrypted file: from somebody who has a key, and from a stranger
filed() { # FROM SUBJECT ID
  printf 'From: %s\r\nTo: Mariam Kobalia <%s>\r\nSubject: %s\r\nDate: %s\r\nMessage-ID: <%s@post.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=f\r\n\r\n--f\r\nContent-Type: text/plain\r\n\r\nThe plan is in the file\r\n--f\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename="plan.pdf.gpg"\r\n\r\nabcdef\r\n--f--\r\n' "$1" $me "$2" "$(date -R)" "$3"
}
filed "$N" "Filed one" filed1 >19.eml; filed "Vera <vera@post.example>" "Filed two" filed2 >20.eml
# An encrypted letter that is attached: neither the name nor the kind says so (352)
{ printf 'From: %s\r\nTo: Mariam Kobalia <%s>\r\nSubject: Filed three\r\nDate: %s\r\nMessage-ID: <filed3@post.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=f\r\n\r\n--f\r\nContent-Type: text/plain\r\n\r\nHere is the old letter\r\n--f\r\nContent-Type: message/rfc822\r\nContent-Disposition: attachment; filename="old letter.eml"\r\n\r\n' "$N" $me "$(date -R)"; cat 5.eml; printf '\r\n--f--\r\n'; } >21.eml
# What can lie inside of an encrypted letter: nothing of it may be left out without a word (436)
part() { printf -- '--%s\r\n%s\r\n\r\n%s\r\n' "$1" "$2" "$3"; } # boundary, headers, content
held() { # subject, the parts on stdin
  { printf 'From: %s\r\nTo: Mariam at work <%s>\r\nSubject: %s\r\nDate: %s\r\nMessage-ID: <%s@post.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=q\r\n\r\n' "$N" $work "$1" "$(date -R)" "$RANDOM$RANDOM"; cat; printf -- '--q--\r\n'; } | tool letter pgp se $nino "" $work
}
ics=$(printf 'BEGIN:VCALENDAR\r\nMETHOD:REQUEST\r\nVERSION:2.0\r\nPRODID:x\r\nBEGIN:VEVENT\r\nUID:held-1@post.example\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:20270301T100000Z\r\nDTEND:20270301T110000Z\r\nSUMMARY:Quiet gathering\r\nORGANIZER;CN=Nino Beridze:mailto:%s\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:%s\r\nEND:VEVENT\r\nEND:VCALENDAR' $nino $work)
{ part q 'Content-Type: text/plain' 'Come'; part q 'Content-Type: text/calendar; method=REQUEST; charset=utf-8' "$ics"; } | held "Held invitation" >22.eml
mail "$N" "Held around" "Words that were sealed" | tool letter pgp se $nino "" $work >whole.txt; split_letter whole.txt # and an invitation that somebody has put around it
{ cat head.txt; printf 'Content-Type: multipart/mixed; boundary=wrap\n\n--wrap\n'; cat part.txt; printf '\n--wrap\nContent-Type: text/calendar; method=REQUEST; charset=utf-8\n\n%s\n--wrap--\n' "$(tr -d '\r' <<<"${ics/held-1/held-2}")"; } | sed 's/$/\r/' >24.eml
png=iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==
{ part q 'Content-Type: multipart/alternative; boundary=a' "$(part a 'Content-Type: text/plain' 'Words of the text part'; part a 'Content-Type: text/html' '<p>Words of the <b>HTML</b> part <img src="cid:one@held"></p>'; printf -- '--a--')"
  part q $'Content-Type: image/png; name="shown.png"\r\nContent-ID: <one@held>\r\nContent-Disposition: inline; filename="shown.png"\r\nContent-Transfer-Encoding: base64' $png
  part q $'Content-Type: image/png; name="lost.png"\r\nContent-ID: <two@held>\r\nContent-Disposition: inline; filename="lost.png"\r\nContent-Transfer-Encoding: base64' $png
  part q $'Content-Type: image/png\r\nContent-Transfer-Encoding: base64' $png
  part q 'Content-Type: message/rfc822' "$(printf 'From: Zaza <zaza@post.example>\r\nSubject: The letter within\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=w\r\n\r\n'; part w 'Content-Type: text/plain' 'Words further in'; part w $'Content-Type: text/plain\r\nContent-Disposition: attachment; filename="deep.txt"' 'deep'; printf -- '--w--')"
  part q $'Content-Type: text/vcard; charset=utf-8; name="tina.vcf"\r\nContent-Disposition: attachment; filename="tina.vcf"' "$(printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Tina Smith\r\nEMAIL:tina@post.example\r\nEND:VCARD')"
  part q 'Content-Type: application/pgp-keys; name="key of zaza.asc"' "$(cat boss.pub)"
  part q 'Content-Type: text/rtf' '{\rtf1 Words in another kind}'
  part q 'Content-Type: message/delivery-status' "$(printf 'Reporting-MTA: dns; post.example\r\n\r\nFinal-Recipient: rfc822; x@post.example')"
  part q $'Content-Type: text/html\r\nContent-Disposition: inline' '<p>A second page of words</p>'
  part q 'Content-Type: application/pkcs7-mime; smime-type=enveloped-data; name="smime.p7m"' 'abcdef'
  part q 'Content-Type: application/octet-stream' 'bytes without a name'; } | held "Held everything" >23.eml
part q 'Content-Type: text/html' '<p>Words beside a picture</p><p><img src="http://far.example/seen?who=mariam" alt="Far picture" width=600 height=300></p>' | held "Far away" >25.eml
if grep -qi autocrypt 13.eml || ! grep -qi '^autocrypt:' 7.eml; then echo "7 must bring its key along, 13 must not"; exit 1; fi

# ── The program ──────────────────────────────────────────────────
home mine
. "$here/../tools/how.sh"
one() { # script: every one starts with the same settings, keys and letters, whatever another has changed, so they run side by side
  n=$(basename "$1" .txt); cp -r "$t/mine" "$t/of-$n"; home "of-$n"
  run=("$program" --demo --size 1400x900 --headless); [ "$n" = lost ] && run=(python3 "$here/reader/box/storm.py" "$program") # there every box is killed
  if out=$(cd "$t" && sed "s#@SHOTS@#$shots#" "$1" >"$n.run" && timeout "${LIMIT:-170}" "${run[@]}" "$n.run" $(ls "$t"/*.eml | sort -V) 2>&1); then echo "ok      seal/$n"
  else code=$?; : >"$t/$n.bad"; echo "FAILED  seal/$n"; how $code; echo "$out" | tail -8 | sed 's/^/        /'; fi
}
for s in "$here"/seal/${ONLY:-*}.txt; do
  while [ "$(jobs -rp | wc -l)" -ge "${AT_ONCE:-4}" ]; do wait -n; done
  one "$s" >"$t/$(basename "$s" .txt).said" 2>&1 &
done
wait
for s in "$here"/seal/${ONLY:-*}.txt; do cat "$t/$(basename "$s" .txt).said"; done
! ls "$t"/*.bad >/dev/null 2>&1
