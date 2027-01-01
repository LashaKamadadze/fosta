#!/usr/bin/env bash
# Rows of the list dragged out of the window: the files are those of the rows that are dragged, whatever else is open,
# and each is whole (336): drag_out.sh PROGRAM. tests/app/live/drag_slow.py does it with a server behind a slow line
set -euo pipefail
program=$(realpath "$1"); dir=$(mktemp -d /tmp/fosta-dragout-XXXXXX); trap 'rm -rf "$dir"' EXIT
export TZ=${TZ:-XXX-14}
bad=0
try() { # NAME, the lines before the drag, the row, what the names begin with, how many files
    mkdir -m 700 "$dir/$1"
    printf 'size 1280 900 1\nwait 300\n%s\ndragover "%s" listitem -40 300\nwait %s\nrelease\nquit\n' "$2" "$3" $((500 * ${FOSTA_PATIENCE:-3})) >"$dir/$1.txt"
    XDG_RUNTIME_DIR=$dir/$1 timeout 60 "$program" --demo --headless "$dir/$1.txt" & local p=$!
    local seen="" n=0
    for _ in $(seq 400); do
        seen=$(find "$dir/$1/fosta-open" -name '*.eml' -size +0 -printf '%f\n' 2>/dev/null | sort) || true
        n=$(printf '%s' "$seen" | grep -c . || true)
        [ "$n" -ge "$5" ] && break
        kill -0 $p 2>/dev/null || break
        sleep .02
    done
    printf '%s\n' "$seen" >"$dir/$1.names"
    wait $p || { bad=1; echo "FAILED  $1: the script"; }
    if [ "$n" = "$5" ] && ! printf '%s\n' "$seen" | grep -qv "^\(Re: \)\?$4.* [0-9]\{4\}-[0-9][0-9]-[0-9][0-9]\( ([0-9]*)\)\?\.eml$"; then echo "ok      $1"
    else bad=1; echo "FAILED  $1: handed over: $seen"; fi
}
parcel="Paravani Parcels, Parcel PV 3088 214 from Oficyna Wiśniewski"
try nothing_open "" "$parcel" "Parcel PV" 2
try another_open $'click "Nino, me, The ხ problem"\nwait 600' "$parcel" "Parcel PV" 2
try two_chosen $'hold ctrl\nclick "'"$parcel"$'"\nclick "Tiksha Ceramics, The winter kiln is open"\nhold' "$parcel" "\(Parcel PV\|The winter kiln\)" 3
# Two letters of one day with one subject: the second has (2), and no name tells our number of the letter
for k in 1 2; do printf 'From: Twin <twin%s@example.org>\r\nTo: me@example.org\r\nSubject: Alike\r\nDate: Fri, 11 Dec 2026 08:0%s:00 +0000\r\nMessage-ID: <%s@example.org>\r\n\r\nNumber %s.\r\n' $k $k $k $k >"$dir/$k.eml"; done
try alike "drop \"House\" treeitem $dir/1.eml
drop \"House\" treeitem $dir/2.eml
wait 800
key /
type Number Alike
key enter
wait 500
key ctrl+a" "Twin, Alike" "Alike" 2
grep -qx "Alike 2026-12-11 (2).eml" "$dir/alike.names" && grep -qx "Alike 2026-12-11.eml" "$dir/alike.names" || { bad=1; echo "FAILED  alike: $(cat "$dir/alike.names")"; }
exit $bad
