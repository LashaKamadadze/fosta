#!/usr/bin/env bash
# The planner on days that are not like others: tests/app/calendar_clock.sh PROGRAM
# The ends of months and years, 29 February, the nights when the clock changes,
# weeks that begin on Sunday or on Monday. The clock stands still (tests/gate/clock.c).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
program=$(realpath "${1:-$here/../../build/fosta}")
dir=$(mktemp -d /tmp/fosta-clock-XXXXXX); trap 'rm -rf "$dir"' EXIT
${CC:-gcc} -shared -fPIC -o "$dir/clock.so" "$here/../gate/clock.c" || exit 1
. "$here/../tools/how.sh"
bad=0
at() { # ZONE "DATE TIME" LOCALE SCRIPT [FILE that the program is given]
    if out=$(TZ=$1 LC_ALL=$3 GATE_NOW=$(TZ=$1 date -d "$2" +%s) LD_PRELOAD=$dir/clock.so ASAN_OPTIONS=${ASAN_OPTIONS:-}:verify_asan_link_order=0 \
        timeout 180 "$program" --demo --headless "$4" ${5:+"$5"} 2>&1); then echo "ok      $1 $2 $3 $(basename "$4")"
    else code=$?; bad=$((bad + 1)); echo "FAILED  $1 $2 $3"; how $code; tail -8 <<<"$out"; fi
}
us=en_US.UTF-8 gb=en_GB.UTF-8

# In Berlin, 25 October 2026, the hour from two to three comes twice. An event in the second one
# (from Lagos, which knows no summer time) stays there when only its title is changed: at one o'clock it is two and a half hours away, not one and a half
printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//t//t//EN\r\nBEGIN:VEVENT\r\nUID:night-1\r\nDTSTAMP:20261001T000000Z\r\nDTSTART;TZID=Africa/Lagos:20261025T023000\r\nDTEND;TZID=Africa/Lagos:20261025T031500\r\nSUMMARY:Night shift\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' >"$dir/night.ics"
cat >"$dir/twice.txt" <<X
size 1280 800 1
cmd go-calendar
wait 300
drop 700 500 $dir/night.ics
wait 900
key esc
wait 200
key d
wait 400
scroll 700 500 0 -3000
wait 500
click "Night shift" event
wait 200
expect "45 min, in 3 hours"
click "Edit"
wait 300
click "Title" text
key ctrl+a
type Long
key enter
wait 300
key esc
click "Long" event
wait 200
expect "45 min, in 3 hours"
X
at Europe/Berlin "2026-10-25 01:00" $gb "$dir/twice.txt"

# A time of that hour cannot say which of the two it is, neither here nor at the server: the form says which one is meant (804). Not in the hour after it, nor where the clocks do not change
cat >"$dir/which.txt" <<'X'
size 1280 900 1
cmd go-calendar
wait 300
key c
wait 200
type Watch 25 October 02:30
click "More details"
wait 400
expect "The clocks go back that night, so this time comes twice. The first one is meant."
click "Starts" text
key ctrl+a
type 25 October 03:30
wait 300
absent "The clocks go back that night, so this time comes twice. The first one is meant."
click "Starts" text
key ctrl+a
type 25 October 01:30
wait 200
click "Ends" text
key ctrl+a
type 02:15
wait 300
expect "The clocks go back that night, so this time comes twice. The first one is meant."
click "All day"
wait 300
absent "The clocks go back that night, so this time comes twice. The first one is meant."
X
at Europe/Berlin "2026-10-24 10:00" $gb "$dir/which.txt"
sed -e '/^expect "The clocks/d; s/^absent "The clocks/never "The clocks/' "$dir/which.txt" >"$dir/never.txt"
at Asia/Tbilisi "2026-10-24 10:00" $gb "$dir/never.txt"

# Late in the evening the next half hour is tomorrow's, and an event that is given only its hour is an hour long
cat >"$dir/late.txt" <<'X'
size 1280 800 1
cmd go-calendar
wait 300
key d
key c
wait 200
type Tea
expect "Friday 1 January, 00:00 to 01:00"
key ctrl+a
type Tea at 23:55
expect "Thu 31 Dec, 23:55 to Fri 1 Jan, 00:55"
key ctrl+a
type Tea tomorrow 9:00
expect "Friday 1 January, 09:00 to 10:00"
key enter
wait 400
expect "Tea" event
X
at Asia/Tbilisi "2026-12-31 23:50" $gb "$dir/late.txt"

# A calendar file with an event early in the morning: the page goes there and shows its card. A series: its next time
printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//t//t//EN\r\nBEGIN:VEVENT\r\nUID:early-1\r\nDTSTAMP:20261001T000000Z\r\nDTSTART:20270312T043000\r\nDTEND:20270312T050000\r\nSUMMARY:Early flight\r\nLOCATION:Gate 4\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' >"$dir/early.ics"
printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//t//t//EN\r\nBEGIN:VEVENT\r\nUID:series-1\r\nDTSTAMP:20261001T000000Z\r\nDTSTART:20260105T220000\r\nDTEND:20260105T230000\r\nRRULE:FREQ=MONTHLY\r\nSUMMARY:Late call\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' >"$dir/series.ics"
cat >"$dir/import.txt" <<X
size 1280 700 1
cmd go-calendar
wait 300
drop 700 500 $dir/early.ics
wait 900
expect "Friday 12 March, 04:30 to 05:00" label
expect "Gate 4"
key esc
wait 200
key m
wait 400
drop 700 500 $dir/series.ics
wait 900
expect "Tuesday 5 January, 22:00 to 23:00" label
X
at Europe/Berlin "2026-12-25 04:00" $gb "$dir/import.txt"
# The same for a file that the program is started with
cat >"$dir/given.txt" <<'X'
size 1280 700 1
wait 900
check view calendar
expect "Friday 12 March, 04:30 to 05:00" label
expect "Gate 4"
X
at Europe/Berlin "2026-12-25 04:00" $gb "$dir/given.txt" "$dir/early.ics"

# On the first of a month the postmark of today is whole, also around a single digit in the first column
for scale in 1 2; do
printf 'size 1280 800 %s\ntheme dark\ncmd go-calendar\nwait 300\nkey d\nwait 400\nshot %s/first.png\n' $scale "$dir" >"$dir/first.txt"
at Asia/Tbilisi "2026-06-01 12:00" $gb "$dir/first.txt"
python3 -B - "$here/../tools" "$dir/first.png" $scale <<'X' || { bad=$((bad + 1)); echo "FAILED  the ring of today is cut, scale $scale"; }
import sys
sys.path.insert(0, sys.argv[1])
from wl_lab import read_png
w, h, px = read_png(sys.argv[2])
s = int(sys.argv[3])
bright = [x / s for x in range(290 * s, 360 * s) if sum(px(x, 94 * s)) > 450]
left, right = min(bright), max(x for x in bright if x < 344)
sys.exit(w != 1280 * s or not 32 <= right - left <= 38)
X
done

at America/New_York "2027-03-14 01:55" $us "$here/calendar.txt"
at Europe/Berlin "2027-03-28 01:50" $gb "$here/calendar.txt"
at Asia/Tbilisi "2026-06-01 14:00" $us "$here/calendar.txt"
at UTC "2028-02-29 23:58" $gb "$here/calendar.txt"
at UTC "2027-01-31 09:00" $us "$here/calendar_hand.txt"
at UTC "2026-12-31 23:59" $us "$here/dates.txt"
[ $bad = 0 ]
