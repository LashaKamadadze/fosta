#!/usr/bin/env bash
# A large calendar file is read for a while. Its events go where new ones went when it was dropped, also if somebody
# says meanwhile that they go elsewhere from now on: tests/app/calendar_meant.sh PROGRAM
set -euo pipefail
program=$(realpath "$1"); dir=$(mktemp -d /tmp/fosta-meant-XXXXXX); trap 'rm -rf "$dir"' EXIT
python3 - "$dir/large.ics" <<'P'
import sys
with open(sys.argv[1], "w", newline="") as f:
    f.write("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//t//t//EN\r\n")
    for i in range(20000):
        f.write(f"BEGIN:VEVENT\r\nUID:m{i}\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:{2000 + i % 30}0312T1000{i % 60:02}\r\nDURATION:PT1H\r\nSUMMARY:{'Meant' if i == 19999 else 'Large'} {i}\r\nDESCRIPTION:{'word ' * 60}\r\nEND:VEVENT\r\n")
    f.write("BEGIN:VEVENT\r\nUID:one\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20310312T100000\r\nDURATION:PT1H\r\nSUMMARY:Meant alone\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n")
P
cat >"$dir/s.txt" <<X
size 1400 900 1
wait 300
cmd go-calendar
wait 400
drop 900 500 $dir/large.ics
rclick "Kvali Studio" checkbox
click "New events go here"
wait 200
expect "Imported 20001 events"
wait 500
shot $dir/m.png
expect "Large 27" heading
expect "Mariam" label
X
"$program" --demo --headless "$dir/s.txt" || { cp "$dir/m.png" "${SHOTS:-/tmp}/" 2>/dev/null; echo "FAILED  calendar_meant"; exit 1; }
# The same for a letter that comes together with them: its mailbox is deleted while they are read. It goes into no other one
printf 'From: Ana <ana@example.org>\r\nTo: me@example.org\r\nSubject: Meant for this mailbox\r\nDate: Fri, 11 Dec 2026 08:00:00 +0000\r\n\r\nHello.\r\n' >"$dir/letter.eml"
cat >"$dir/t.txt" <<X
size 1400 900 1
wait 300
drop "House" treeitem $dir/letter.eml + $dir/large.ics
rclick "House" treeitem
click "Delete"
wait 200
key tab
click "Delete" button
expect "“letter.eml”: The mailbox is no longer there."
never "Imported 1 letter into Inbox"
key /
type Meant for this mailbox
key enter
wait 400
never "Ana, Meant for this mailbox" listitem
X
"$program" --demo --headless "$dir/t.txt" || { echo "FAILED  letter_meant"; exit 1; }
echo "ok      calendar_meant"
