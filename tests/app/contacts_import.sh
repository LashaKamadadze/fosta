#!/usr/bin/env bash
# Address books of other programs, dropped on the contacts and on the settings: tests/app/contacts_import.sh PROGRAM
set -uo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
here=$(cd "$(dirname "$0")" && pwd)
dir=$(mktemp -d /tmp/fosta-book-XXXXXX); trap 'rm -rf "$dir"' EXIT
. "$(dirname "$0")/../tools/how.sh"
bad=0
try() { # NAME, the script on standard input. ONLY=NAME: this one alone. PATIENT=N: what it waits for may take N seconds
    [ -z "${ONLY:-}" ] || [ "$ONLY" = "$1" ] || { cat >/dev/null; return 0; }
    [ -z "${KEEPS:-}" ] || trap - EXIT; { echo "size 1280 800 1"; echo "wait 300"; echo "cmd go-contacts"; echo "wait 300"; cat; } >"$dir/$1.txt"
    if out=$(FOSTA_PATIENCE=${PATIENT:-${FOSTA_PATIENCE:-1}} timeout 180 "$program" --demo --headless "$dir/$1.txt" 2>&1); then echo "ok      $1"; else code=$?; bad=1; echo "FAILED  $1"; how $code; tail -8 <<<"$out"; fi
}
printf 'First Name,Last Name,E-mail 1 - Label,E-mail 1 - Value,Phone 1 - Label,Phone 1 - Value,Notes\nSalome,Kancheli,Work,salome@letters.example,Mobile,599 10 20 30,"Two\nlines"\n' >"$dir/google.csv"
printf 'dn: cn=Otar,mail=otar@post.example\nobjectclass: person\ncn: Otar Lomidze\nmail: otar@post.example\n\ndn: cn=Choir\nobjectclass: groupOfNames\ncn: Choir of Otar\nmember: cn=Otar,mail=otar@post.example\n' >"$dir/BOOK.LDIF"
printf 'Date,Amount\n1,2\n' >"$dir/money.csv"
printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Nino Beridze\r\nEMAIL:nino.beridze@post.example\r\nTEL;TYPE=WORK:+995 32 2 00 00 01\r\nEND:VCARD\r\n' >"$dir/nino.vcf"
try table <<X
drop 700 500 $dir/google.csv
expect "Imported 1 contact"
click "Salome Kancheli" listitem
expect "salome@letters.example"
expect "599 10 20 30"
check undo Imported 1 contact
cmd undo
wait 200
absent "Salome Kancheli" listitem
X
try ldif <<X
drop 700 500 $dir/BOOK.LDIF
wait 300
click "Choir of Otar" treeitem
wait 200
expect "Otar Lomidze" listitem
absent "Nino Beridze" listitem
X
try no_book <<X
drop 700 500 $dir/money.csv
expect "No names or addresses were found in this file."
X
# Somebody who is there already gains what is new and loses nothing (defect 335)
try known <<X
drop 700 500 $dir/nino.vcf
wait 300
click "Nino Beridze" listitem
wait 200
expect "+995 32 2 00 00 01"
expect "+995 555 01 00 14"
expect "Allergic to walnuts"
X
# The settings take the same files (Import from another program)
try settings <<X
cmd settings
click "Accounts" tab
wait 300
drop "Import from another program" label $dir/google.csv
expect "Imported 1 contact" alert
wait 7000
absent "Imported 1 contact" alert
drop "Import from another program" label $dir/BOOK.LDIF
wait 300
expect "Imported 1 contact" alert
drop "Import from another program" label $dir/money.csv
expect "No names or addresses were found in this file."
X
# The same file twice, and one with two of the same people: it says who was there already, nobody is there twice, not even
# those without an address, and Undo takes back what was done (defect 376)
printf 'Name,Email,Phone,Company\nGvantsa Test,gvantsa@five.example,,\nLevan Test,,599 11 11 11,\nPost Office Test,,,Post\n' >"$dir/three.csv"
printf 'Name,Email,Phone,Company\nGvantsa Test,gvantsa@five.example,,\nLevan Test,,599 11 11 11,\nDato Test,dato@five.example,,\nMaka Test,,599 22 22 22,\n' >"$dir/four.csv"
try twice <<X
drop 700 500 $dir/three.csv
expect "Imported 3 contacts" alert
check undo Imported 3 contacts
drop 700 500 $dir/three.csv
expect "There were no new contacts in this file." alert
check undo Imported 3 contacts
drop 700 500 $dir/four.csv
expect "Imported 2 contacts, 2 were there already" alert
check undo Imported 2 contacts
key /
type Test
wait 300
expect "All contacts" treeitem
shot $dir/twice.png
cmd undo
wait 200
absent "Dato Test" listitem
expect "Levan Test" listitem
click "Import, export, duplicates"
click "Find duplicates"
wait 300
expect "Duplicates" heading
never "Merge" button
X
# One quote that is never closed costs nobody (373); what is left out is said, words are no address (374), labels are
# groups and one Undo takes back the people and the groups (375), and an Outlook that speaks German (377)
{ echo 'First Name,Last Name,E-mail 1 - Value'; for i in $(seq 40); do [ $i = 10 ] && printf '"'; echo "Levan$i,Test,t$i@five.example"; done; } >"$dir/quote.csv"
printf 'First Name,Last Name,Labels,E-mail Address,E-mail Type\nZura,Test,* myContacts ::: Climbers,z@five.example,SMTP\nEka,Test,Climbers,/o=ExchangeLabs/ou=x/cn=abc,EX\n,,Climbers,,\nBad,Test,,not an address,\n' >"$dir/office.csv"
printf '"Vorname","Weitere Vornamen","Nachname","Firma","E-Mail-Adresse","E-Mail: Angezeigter Name","Mobiltelefon"\n"Petra","","Schäfer","","petra@example.de","Petra Schäfer","+49 171 3"\n' >"$dir/deutsch.csv"
try quote <<X
drop 700 500 $dir/quote.csv
expect "Imported 40 contacts" alert
key /
type t10@five
expect "Levan10 Test" listitem
X
try office <<X
drop 700 500 $dir/office.csv
expect "Imported 3 contacts. 1 line had no name, address or number. 1 address was left out" alert
expect "Climbers" treeitem
click "Climbers" treeitem
wait 200
expect "Zura Test" listitem
expect "Eka Test" listitem
absent "Bad Test" listitem
click "All contacts" treeitem
click "Bad Test" listitem
expect "not an address"
absent "Write" button
cmd undo
wait 200
absent "Climbers" treeitem
absent "Zura Test" listitem
X
try deutsch <<X
drop 700 500 $dir/deutsch.csv
expect "Imported 1 contact" alert
click "Petra Schäfer" listitem
expect "petra@example.de"
expect "+49 171 3"
X
[ -n "${SHOTS:-}" ] && cp "$dir/twice.png" "$SHOTS/" 2>/dev/null
# A file that does not say its character set (969). Where there is no doubt nobody is asked; else the person sees the names and chooses, and until then nothing is brought in
card() { printf 'BEGIN:VCARD\r\nVERSION:2.1\r\nN:%s;%s\r\nTEL;CELL:%s\r\nEND:VCARD\r\n' "$2" "$1" "$3"; }
{ card Иван Петров 1; card Мария Смирнова 2; } | iconv -t KOI8-R >"$dir/koi.vcf"
{ card Karel Čapek 1; card Anna Smith 2; } | iconv -t CP1250 >"$dir/czech.vcf"
{ card Şule Yıldız 1; card Иван Петров 2; card Jan Kamiński 3; } >"$dir/utf8.vcf"
try set_sure <<X
drop 700 500 $dir/koi.vcf
expect "Imported 2 contacts"
never "Can you read these names?"
click "Search contacts"
type Петров
expect "Иван Петров" listitem
X
try set_utf8 <<X
drop 700 500 $dir/utf8.vcf
expect "Imported 3 contacts"
never "Can you read these names?"
click "Search contacts"
type Kamiński
expect "Jan Kamiński" listitem
X
try set_asked <<X
drop 700 500 $dir/czech.vcf
expect "Can you read these names?"
expect "Karel Èapek"
never "Imported 2 contacts"
click "Character set" combobox
type Central European (Win
key enter
expect "Karel Čapek"
key enter
expect "Imported 2 contacts"
never "Can you read these names?"
click "Search contacts"
type Čapek
expect "Karel Čapek" listitem
X
# Meanwhile the file has become a shorter one: who was shown stood at places that are no longer there
{ printf 'BEGIN:VCARD\r\nVERSION:2.1\r\nN:Plain;One\r\nNOTE:\xc8apek\r\nEND:VCARD\r\n'; for i in 1 2 3 4 5 6 7 8 9; do card "Plain$i" Two 1; done; card Karel Čapek 1 | iconv -t CP1250; } >"$dir/long.vcf"
{ card Karel Čapek 1; } | iconv -t CP1250 >"$dir/short.vcf"
cat >"$dir/set_shorter.txt" <<X
size 1400 900 1
wait 300
cmd go-contacts
wait 300
drop 700 500 $dir/long.vcf
expect "Can you read these names?"
wait 800
print asked
wait 1500
click "Character set" combobox
type Central European (Win
key enter
expect "Karel Čapek"
wait 800
X
XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-$dir} "$program" --demo --headless "$dir/set_shorter.txt" >"$dir/shorter.out" 2>&1 & shorter=$!
until grep -q asked "$dir/shorter.out" || ! kill -0 $shorter 2>/dev/null; do sleep .05; done
cp "$dir/short.vcf" "$dir/long.vcf"
if wait $shorter; then echo "ok      set_shorter"; else bad=1; echo "FAILED  set_shorter"; tail -5 "$dir/shorter.out"; fi
try set_not_wanted <<X
drop 700 500 $dir/czech.vcf
expect "Can you read these names?"
key esc
absent "Can you read these names?"
wait 300
never "Imported 2 contacts"
drop 700 500 $dir/koi.vcf
expect "Imported 2 contacts"
X
# The same for tables, and for contacts that came with a letter
{ echo "First Name,Last Name,E-mail Address"; echo "Karel,Čapek,kc@example.org"; } | iconv -t CP1250 >"$dir/czech.csv"
{ echo "Name,E-mail Address"; echo "田中 太郎,tanaka@example.org"; echo "佐藤 花子,sato@example.org"; } | iconv -t CP932 >"$dir/japan.csv"
try table_sure <<X
drop 700 500 $dir/japan.csv
expect "Imported 2 contacts"
never "Can you read these names?"
click "Search contacts"
type 田中
expect "田中 太郎" listitem
X
try table_asked <<X
drop 700 500 $dir/czech.csv
expect "Can you read these names?"
expect "Karel Èapek"
never "Imported 1 contact"
click "Character set" combobox
type Central European (Win
key enter
expect "Karel Čapek"
key enter
expect "Imported 1 contact"
click "Search contacts"
type Čapek
expect "Karel Čapek" listitem
X
{ printf 'From: Lia Example <lia@far.example>\r\nTo: mariam@kobalia.example\r\nSubject: My new address\r\nDate: %s\r\nMessage-ID: <card@far.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nHere it is.\r\n--b\r\nContent-Type: text/vcard; name=karel.vcf\r\nContent-Disposition: attachment; filename=karel.vcf\r\nContent-Transfer-Encoding: base64\r\n\r\n' "$(LC_ALL=C date -R)"; base64 "$dir/czech.vcf"; printf -- '--b--\r\n'; } >"$dir/card.eml"
try in_a_letter <<X
cmd go-inbox
wait 300
drop "Inbox" treeitem $dir/card.eml
wait 900
cmd go-inbox
wait 300
click "Lia Example, My new address" listitem
wait 900
click "karel.vcf"
expect "“karel.vcf” does not say in which character set it was written."
expect "Karel Èapek"
$([ -z "${SHOTS:-}" ] || echo "shot $SHOTS/in_a_letter.png")
click "Character set" combobox
type Central European (Win
key enter
expect "Karel Čapek"
click "Add all to the contacts"
expect "Added to the contacts"
key esc
cmd go-contacts
wait 300
click "Search contacts"
type Čapek
expect "Karel Čapek" listitem
X
# Who chooses another set and presses Add at once means the names in that set, also when the preview is closed before they are there. A long note makes the reading slow enough for that
{ printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nN:\310apek;Pavel;;;\r\nFN:Pavel \310apek\r\nTEL:+420 2\r\nNOTE:'; head -c 9000000 /dev/zero | tr '\0' x; printf '\r\nEND:VCARD\r\n'; } >"$dir/long.vcf"
{ printf 'From: Lia Example <lia@far.example>\r\nTo: mariam@kobalia.example\r\nSubject: A long card\r\nDate: %s\r\nMessage-ID: <long@far.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nHere it is.\r\n--b\r\nContent-Type: text/vcard; name=long.vcf\r\nContent-Disposition: attachment; filename=long.vcf\r\nContent-Transfer-Encoding: base64\r\n\r\n' "$(LC_ALL=C date -R)"; base64 "$dir/long.vcf"; printf -- '--b--\r\n'; } >"$dir/long.eml"
try add_at_once <<X
cmd go-inbox
drop "Inbox" treeitem $dir/long.eml
expect "Imported 1 letter into Inbox" alert
cmd go-inbox
click "Lia Example, A long card" listitem
click "long.vcf"
expect "Pavel Èapek"
click "Character set" combobox
type Central European (Win
key enter
click "Add to the contacts"
key esc
expect "Added Pavel Čapek to your contacts"
cmd go-contacts
click "Search contacts"
type Pavel
expect "Pavel Čapek" listitem
never "Pavel Èapek" listitem
X
# Who is there already is not called added, whether the names had to be read once more or stood there
try add_again <<X
cmd go-inbox
drop "Inbox" treeitem $dir/long.eml
expect "Imported 1 letter into Inbox" alert
cmd go-inbox
click "Lia Example, A long card" listitem
click "long.vcf"
expect "Pavel Èapek"
click "Character set" combobox
type Central European (Win
key enter
click "Add to the contacts"
key esc
expect "Added Pavel Čapek to your contacts"
click "long.vcf"
expect "Pavel Èapek"
click "Character set" combobox
type Central European (Win
key enter
click "Add to the contacts"
key esc
expect "1 was there already"
click "long.vcf"
expect "Pavel Èapek"
click "Character set" combobox
type Central European (Win
key enter
expect "Pavel Čapek"
click "Add to the contacts"
expect "1 was there already"
never "Added to the contacts"
X
# One set, and while that is being read another one: the last choice counts, for what is shown and for what is added
try add_the_last <<X
cmd go-inbox
drop "Inbox" treeitem $dir/long.eml
expect "Imported 1 letter into Inbox" alert
cmd go-inbox
click "Lia Example, A long card" listitem
click "long.vcf"
expect "Pavel Èapek"
click "Character set" combobox
type Cyrillic (Win
key enter
click "Character set" combobox
type Central European (Win
key enter
click "Add to the contacts"
key esc
expect "Added Pavel Čapek to your contacts"
never "Pavel Иapek"
X
# It cannot be read, for every box dies between the two pictures: before Add that is said, and what stands there stays; after Add nothing is added, and that is said as well
{ echo "size 1280 800 1"; cat <<X
cmd go-inbox
drop "Inbox" treeitem $dir/long.eml
expect "Imported 1 letter into Inbox" alert
cmd go-inbox
click "Lia Example, A long card" listitem
click "long.vcf"
expect "Pavel Èapek"
shot storm.png
click "Character set" combobox
type Central European (Win
key enter
expect "The contacts could not be read in this character set."
expect "Pavel Èapek"
shot calm.png
quit
X
} >"$dir/set_failed.txt"
{ echo "size 1280 800 1"; cat <<X
cmd go-inbox
drop "Inbox" treeitem $dir/long.eml
expect "Imported 1 letter into Inbox" alert
cmd go-inbox
click "Lia Example, A long card" listitem
click "long.vcf"
expect "Pavel Èapek"
shot storm.png
click "Character set" combobox
type Central European (Win
key enter
click "Add to the contacts"
key esc
shot kill.png
expect "The contacts could not be read in this character set, so nothing was added."
shot calm.png
cmd go-contacts
click "Search contacts"
type Pavel
never "Pavel Čapek" listitem
never "Pavel Èapek" listitem
quit
X
} >"$dir/late_add_failed.txt"
for failed in set_failed late_add_failed; do
    [ -z "${ONLY:-}" ] || [ "$ONLY" = $failed ] || continue
    if out=$(cd "$dir" && timeout 180 python3 "$here/reader/box/storm.py" "$program" $failed.txt 2>&1); then echo "ok      $failed"; else code=$?; bad=1; echo "FAILED  $failed"; how $code; tail -8 <<<"$out"; fi
done
# People that come with a letter: one who is known, one who is new; added with one button (the program fell over here)
printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Nino Beridze\r\nEMAIL:nino.beridze@post.example\r\nEND:VCARD\r\nBEGIN:VCARD\r\nVERSION:3.0\r\nFN:Lia Example\r\nEMAIL:lia@far.example\r\nEND:VCARD\r\n' >"$dir/both.vcf"
{ printf 'From: Lia Example <lia@far.example>\r\nTo: mariam@kobalia.example\r\nSubject: Two addresses\r\nDate: %s\r\nMessage-ID: <two@far.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nHere.\r\n--b\r\nContent-Type: text/vcard; name=both.vcf\r\nContent-Disposition: attachment; filename=both.vcf\r\nContent-Transfer-Encoding: base64\r\n\r\n' "$(LC_ALL=C date -R)"; base64 "$dir/both.vcf"; printf -- '--b--\r\n'; } >"$dir/both.eml"
try people_in_a_letter <<X
cmd go-inbox
wait 300
drop "Inbox" treeitem $dir/both.eml
wait 900
cmd go-inbox
wait 300
click "Lia Example, Two addresses" listitem
wait 900
click "both.vcf"
wait 600
click "Add all to the contacts"
wait 600
expect "Added to the contacts, 1 was there already"
key esc
cmd go-contacts
wait 300
expect "Lia Example" listitem
X

# One file is good and the other holds too many: both are said, the second one by its name
printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Goga Good\r\nEMAIL:goga@far.example\r\nEND:VCARD\r\n' >"$dir/good.vcf"
awk 'BEGIN { printf "\xef\xbb\xbf"; for (i = 0; i < 200001; i++) printf "BEGIN:VCARD\r\nFN:N%d\r\nEND:VCARD\r\n", i }' >"$dir/big.vcf"
# And the same file in a letter: it says so as well, and there is nothing to press
{ printf 'From: Lia Example <lia@far.example>\r\nTo: mariam@kobalia.example\r\nSubject: Far too many\r\nDate: %s\r\nMessage-ID: <many@far.example>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nHere.\r\n--b\r\nContent-Type: text/vcard; charset=utf-8; name=all.vcf\r\nContent-Disposition: attachment; filename=all.vcf\r\n\r\n' "$(LC_ALL=C date -R)"; cat "$dir/big.vcf"; printf -- '--b--\r\n'; } >"$dir/all.eml"
# 200 001 people take a busy machine longer than anything else here. The program itself gives up after 15 seconds of reading (BOX_PATIENCE), and says another thing then
PATIENT=30 try too_many_in_a_letter <<X
cmd go-inbox
wait 300
drop "Inbox" treeitem $dir/all.eml
expect "Imported 1 letter into Inbox"
cmd go-inbox
wait 300
click "Lia Example, Far too many" listitem
expect "all.vcf"
wait 1000
click "all.vcf"
expect "There are more than 200000 contacts in this file. Nothing was imported. Split it into smaller files."
never "Add all to the contacts"
X
PATIENT=30 try one_good_one_not <<X
drop 700 500 $dir/good.vcf + $dir/big.vcf
wait 6000
expect "“big.vcf”: There are more than 200000 contacts in this file."
expect "Imported 1 contact"
expect "Goga Good" listitem
$([ -z "${SHOTS:-}" ] || echo "shot $SHOTS/one_good_one_not.png")
X
exit $bad
