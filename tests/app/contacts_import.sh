#!/usr/bin/env bash
# Address books of other programs, dropped on the contacts and on the settings: tests/app/contacts_import.sh PROGRAM
set -uo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
dir=$(mktemp -d /tmp/fosta-book-XXXXXX); trap 'rm -rf "$dir"' EXIT
. "$(dirname "$0")/../tools/how.sh"
bad=0
try() { # NAME, the script on standard input
    { echo "size 1280 800 1"; echo "wait 300"; echo "cmd go-contacts"; echo "wait 300"; cat; } >"$dir/$1.txt"
    if out=$(timeout 180 "$program" --demo --headless "$dir/$1.txt" 2>&1); then echo "ok      $1"; else code=$?; bad=1; echo "FAILED  $1"; how $code; tail -8 <<<"$out"; fi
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
exit $bad
