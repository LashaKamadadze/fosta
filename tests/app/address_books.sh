#!/usr/bin/env bash
# Address books of other programs, as .csv and .ldif, wherever the program takes a .vcf: named at the start (so does a
# file manager), and dropped on the list or a mailbox. tests/app/address_books.sh [program]
here=$(cd "$(dirname "$0")" && pwd)
program=$(realpath "${1:-$here/../../build/fosta}")
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
printf 'Name,Given Name,Family Name,E-mail 1 - Value,Phone 1 - Value\r\nZaza Table,Zaza,Table,zaza@table.example,+995 555 01 02 03\r\n' >"$tmp/google.csv"
printf 'dn: cn=Lali Line,mail=lali@line.example\nobjectclass: top\nobjectclass: person\ngivenName: Lali\nsn: Line\ncn: Lali Line\nmail: lali@line.example\n' >"$tmp/thunderbird.ldif"
printf 'Year;Rain;Sun\n2024;12;9\n2025;14;8\n' >"$tmp/weather.csv"
. "$(dirname "$0")/../tools/how.sh"
bad=0
run() { # NAME ARGUMENT ... : the script comes from the standard input
    name=$1; shift
    cat >"$tmp/$name.txt"
    if out=$(cd "$tmp" && timeout 60 "$program" --demo --headless "$tmp/$name.txt" "$@" 2>&1) && ! grep -q "runtime error" <<<"$out"; then echo "ok      $name"
    else code=$?; bad=1; echo "FAILED  $name"; how $code; echo "$out" | tail -5 | sed 's/^/        /'; fi
}
nobody='No names or addresses were found in this file.'
run given_csv "$tmp/google.csv" <<'S'
wait 300
check view contacts
expect "Imported" alert
expect "Zaza Table"
quit
S
run given_ldif "$tmp/thunderbird.ldif" <<'S'
wait 300
check view contacts
expect "Lali Line"
quit
S
run given_no_book "$tmp/weather.csv" <<S
wait 300
expect "$nobody" alert
check writing 0
quit
S
run dropped <<S
size 1280 800 1
wait 300
drop 440 400 $tmp/google.csv
expect "Imported" alert
drop "Archive" treeitem $tmp/thunderbird.ldif
expect "Imported" alert
absent "$nobody" alert
drop 440 400 $tmp/weather.csv
expect "$nobody" alert
key ctrl+3
size 1280 2600 1
wait 300
expect "Lali Line"
expect "Zaza Table"
quit
S
exit $bad
