#!/usr/bin/env bash
# An address book and a calendar that take their time to be read, since their box stands still: the window goes on, says that it
# reads, and brings everything in afterwards; a second one waits its turn; quitting asks (499). tests/app/slow_book.sh [program]
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
program=$(realpath "${1:-$here/../../build/fosta}")
dir=$(mktemp -d /tmp/fosta-slow-XXXXXX); trap 'rm -rf "$dir"' EXIT
. "$here/../tools/how.sh"
printf 'Name,Email\nSalome Kancheli,salome@letters.example\n' >"$dir/one.csv"
printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Otar Lomidze\r\nEMAIL:otar@post.example\r\nEND:VCARD\r\n' >"$dir/two.vcf"
awk 'BEGIN { printf "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:x\r\n"; for (i = 1; i <= 4000; i++) printf "BEGIN:VEVENT\r\nUID:slow%d@old.example\r\nDTSTAMP:20261201T100000Z\r\nDTSTART:202703%02dT%02d0000\r\nDTEND:202703%02dT%02d3000\r\nSUMMARY:Slow %d\r\nEND:VEVENT\r\n", i, i % 28 + 1, i % 24, i % 28 + 1, i % 24, i; printf "END:VCALENDAR\r\n" }' >"$dir/many.ics" # long enough that its box is caught
cat >"$dir/hold.py" <<'P'
import os, signal, sys, time
def under(p):
    out = [] # each thread has its own
    try:
        for t in os.listdir(f"/proc/{p}/task"): out += [int(x) for x in open(f"/proc/{p}/task/{t}/children").read().split()]
    except OSError: pass
    return out
def box(p):
    try: a = open(f"/proc/{p}/cmdline", "rb").read().split(b"\0")
    except OSError: return False
    return a[:2] == [b"fosta-box", b"--box"] and a[2] != b"0"
end, held = time.time() + 8, set()
while time.time() < end and os.path.exists(f"/proc/{sys.argv[1]}"): # without a pause: a box that is started for the file must not get done before
    for f in under(int(sys.argv[1])):
        for b in under(f):
            if b not in held and box(b):
                try: os.kill(b, signal.SIGSTOP); held.add(b)
                except OSError: pass
def there():
    try: return open(f"/proc/{sys.argv[1]}/stat").read().rsplit(")", 1)[1].split()[0] != "Z"
    except OSError: return False
if not there(): time.sleep(.4) # the kernel ends those that have locked themselves in together with the program, standing still or not;
for b in held:                 # one that was stopped before that would stay for good (567)
    if there(): os.kill(b, signal.SIGCONT) if box(b) else None
    elif box(b):
        if "Seccomp:\t2" in open(f"/proc/{b}/status").read(): print("a box is left:", b); sys.exit(1)
        os.kill(b, signal.SIGKILL)
P
bad=0
try() { # NAME, the script on standard input. Its boxes for files (0 is for letters), those that wait ready too, stand still for eight seconds
    { echo "size 1280 800 1"; echo "wait 2000"; cat; } >"$dir/$1.txt"
    FOSTA_PATIENCE=20 timeout 170 "$program" --demo --headless "$dir/$1.txt" >"$dir/$1.out" 2>&1 & local p=$!
    python3 "$dir/hold.py" "$p" >"$dir/$1.held" & local h=$!
    if wait "$p" && { [ "$1" != leaving ] || grep -q ^asked "$dir/$1.out"; }; then echo "ok      $1"; else code=$?; bad=1; echo "FAILED  $1"; how $code; tail -8 "$dir/$1.out"; fi
    wait "$h" || { bad=1; echo "FAILED  $1"; cat "$dir/$1.held"; }
}
try book <<X
drop 440 500 $dir/one.csv
drop 440 500 $dir/two.vcf
click "Tiksha Ceramics, The winter kiln is open" listitem
check letter The winter kiln
expect "Reading the file"
check undo nothing
expect "Imported 1 contact"
never "Reading the file"
check undo Imported 1 contact
key ctrl+z
expect "Undone: Imported 1 contact"
cmd go-contacts
expect "Salome Kancheli" listitem
never "Otar Lomidze"
quit
X
try dates <<X
cmd go-calendar
drop 900 500 $dir/many.ics
expect "Reading the file"
click "Day"
expect "Imported 4000 events"
quit
X
try leaving <<X
drop 440 500 $dir/one.csv
wait 300
cmd quit
expect "Leave without saving?" dialog
print asked
click "Leave" button
wait 1000
X
exit $bad
