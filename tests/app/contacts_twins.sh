#!/usr/bin/env bash
# Who is merged can be read in a narrow window, whatever the language and the size of the text: the name stands beside the
# stamps, and the button does not (501).   tests/app/contacts_twins.sh [program]
set -euo pipefail
program=$(realpath "${1:-$(dirname "$0")/../../build/fosta}")
d=$(mktemp -d /tmp/fosta-twins-XXXXXX); trap 'rm -rf "$d"' EXIT
export FOSTA_HOME_OK=1 HOME=$d XDG_CONFIG_HOME=$d/config XDG_DATA_HOME=$d/data XDG_CACHE_HOME=$d/cache LC_ALL=C.UTF-8
printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:%s\r\nEMAIL:%s\r\nEND:VCARD\r\n' "Beridze Nino" n@k.example "Nino  Beridze" n@k2.example >"$d/two.vcf"
mkdir -p "$d/config/fosta"
try() { # LANGUAGE SCALE WIDTH, and four words of the interface
    printf 'language = %s\ntext_scale = %s\n' "$1" "$2" >"$d/config/fosta/settings"
    cat >"$d/s.txt" <<S
size $3 800 1
cmd go-contacts
wait 300
drop $(($3 / 2)) 500 $d/two.vcf
wait 1000
click "$4"
wait 200
click "$5"
wait 400
click "Beridze Nino" label
wait 300
expect "Beridze Nino" label
click "$6" button
wait 300
absent "Beridze Nino" label
expect "$7" alert
S
    "$program" --demo --headless "$d/s.txt" --size "$3x800" || { echo "NOT at $3 px, $1, $2"; exit 1; }
}
for width in 420 560 1000; do
    for scale in 1 1.5; do
        try en $scale $width "Import, export, duplicates" "Find duplicates" "Merge" "Merged 3 contacts into one"
        try ka $scale $width "გადმოტანა, ფაილად შენახვა, დუბლიკატები" "დუბლიკატების პოვნა" "გაერთიანება" "3 კონტაქტი გაერთიანდა"
    done
done
echo ok
