#!/usr/bin/env bash
# A day with thousands of events, far east of Greenwich: whole days come first, and how many more there are than can be
# drawn is said: tests/app/calendar_many.sh PROGRAM
set -euo pipefail
program=$(realpath "$1"); dir=$(mktemp -d /tmp/fosta-many-XXXXXX); trap 'rm -rf "$dir"' EXIT
export TZ=XXX-13
python3 - "$dir/many.ics" <<'P'
import sys
with open(sys.argv[1], "w", newline="") as f:
    f.write("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//t//t//EN\r\n")
    for i in range(5000):
        f.write(f"BEGIN:VEVENT\r\nUID:m{i}\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20310312T{i * 11 // 5000:02}{i % 60:02}00\r\nDURATION:PT5M\r\nSUMMARY:Morning {i}\r\nEND:VEVENT\r\n")
    f.write("BEGIN:VEVENT\r\nUID:late\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20310312T150000\r\nDURATION:PT1H\r\nSUMMARY:Afternoon\r\nEND:VEVENT\r\n")
    f.write("BEGIN:VEVENT\r\nUID:whole\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;VALUE=DATE:20310312\r\nSUMMARY:The whole of it\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n")
P
cat >"$dir/s.txt" <<X
size 1400 900 1
wait 300
cmd go-calendar
wait 400
key d
drop 900 500 $dir/many.ics
expect "Imported 5002 events"
wait 600
key esc
wait 200
expect "Wednesday 12 March 2031" button
expect "The whole of it" event
# 600 of them are drawn. The demo may have something of its own on that day
expect "440" label
shot $dir/m.png
key m
wait 500
expect "The whole of it" event
# who is free: the clash in the afternoon is the five thousandth and first of that day
key c
wait 300
type Tea 12 march 2031 15:00
wait 200
click "More details"
wait 500
click "Guests" text
type nino
wait 400
key enter
wait 500
expect "Someone is busy"
key esc
wait 200
click "Leave" button
wait 300
# in a narrow window the month has only numbers, and the day stands below it
size 420 800 1
wait 500
tells "Wednesday 12 March 2031" 500
scroll 200 700 0 90000
wait 300
expect "440" label
X
FOSTA_PATIENCE=${FOSTA_PATIENCE:-5} "$program" --demo --headless "$dir/s.txt" || { cp "$dir/m.png" "${SHOTS:-/tmp}/many.png" 2>/dev/null; echo "FAILED  calendar_many"; exit 1; }
# Hundreds that were declined: in the narrow month they are neither counted nor have they a colour. The demo has something of its own on some
# days, and today decides on which: so that day has to say what it says when only the next one has got something
python3 - "$dir" <<'P'
import sys
def write(name, day, n, more):
    with open(f"{sys.argv[1]}/{name}.ics", "w", newline="") as f:
        f.write("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//t//t//EN\r\n")
        for i in range(n):
            f.write(f"BEGIN:VEVENT\r\nUID:{name}{i}\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:203103{day}T{i // 60:02}{i % 60:02}00\r\nDURATION:PT5M\r\nSUMMARY:No {i}\r\n{more}END:VEVENT\r\n")
        f.write("END:VCALENDAR\r\n")
write("no", 13, 650, "ORGANIZER:mailto:x@example.org\r\nATTENDEE;PARTSTAT=DECLINED:mailto:mariam@kobalia.example\r\n")
write("other", 14, 2, "")
P
says() { # FILE EVENTS: what stands beside the 13th when they have been imported
    cat >"$dir/n.txt" <<X
size 420 800 1
wait 300
cmd go-calendar
key m
wait 300
drop 200 500 $dir/$1.ics
expect "Imported $2 events"
wait 600
key esc
wait 200
key m
wait 500
expect "Thursday 13 March 2031" button
expect "Friday 14 March 2031" button
tells "Thursday 13 March 2031" what it never says
X
    said=$("$program" --demo --headless "$dir/n.txt" 2>&1) || true
    case $said in *"it tells: "*) echo "${said##*it tells: }" ;; *) echo "$said"; return 1 ;; esac
}
without=$(says other 2) || { echo "$without"; echo "FAILED  calendar_many, the day alone"; exit 1; }
with=$(says no 650) || { echo "$with"; echo "FAILED  calendar_many, declined"; exit 1; }
[ "$with" = "$without" ] || { echo "FAILED  calendar_many: declined ones are counted: $with, and without them $without"; exit 1; }
[ -n "${SHOTS:-}" ] && cp "$dir/m.png" "$SHOTS/many.png"
echo "ok      calendar_many"
