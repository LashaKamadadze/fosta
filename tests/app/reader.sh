#!/usr/bin/env bash
# The open letter, driven without a screen. A headless run opens and prints
# nothing, it only logs what it would hand to other programs; the files for
# them land in a runtime directory made for the test. tests/app/reader.sh [program]
here=$(cd "$(dirname "$0")" && pwd)
program=$(realpath "${1:-$here/../../build/fosta}")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -m 700 "$tmp/run" "$tmp/seen"
mkdir -p "$tmp/run/fosta-open/4194999-1"; echo left >"$tmp/run/fosta-open/4194999-1/crashed.pdf" # by a run that did not end well
export XDG_RUNTIME_DIR="$tmp/run" TZ=Asia/Tbilisi FOSTA_LOG=1
export FOSTA_PATIENCE=${FOSTA_PATIENCE:-10} # seconds that a script waits for what it expects: a PDF takes its time on a busy machine
unset WAYLAND_DISPLAY DISPLAY DBUS_SESSION_BUS_ADDRESS HYPRLAND_INSTANCE_SIGNATURE
. "$here/../tools/how.sh"
bad=0
# What it hands over is gone when it ends: what came to the printer is kept here meanwhile
(while sleep .1; do for f in "$tmp"/run/fosta-open/*/letter.pdf; do cp -f "$f" "$tmp/seen/$(basename "$(dirname "$f")").pdf" 2>/dev/null; done; done) & watcher=$!
trap 'kill $watcher; rm -rf "$tmp"' EXIT
python3 "$here/reader/today.py" "$here/reader/mail" "$tmp/mail" && python3 "$here/reader/today.py" "$here/reader/box" "$tmp/box" || exit 1
for script in "$here"/reader/${ONLY:-*}.txt; do
    name=reader/$(basename "$script" .txt)
    mail=("$tmp/mail/$(basename "$script" .txt)"*.eml); [ -e "${mail[0]}" ] || mail=()
    if (cd "$tmp" && timeout "${LIMIT:-180}" "$program" --demo --headless "$script" ${mail[@]+"${mail[@]}"}) >"$tmp/out" 2>&1 && ! grep -q "runtime error" "$tmp/out"; then echo "ok      $name"
    else code=$?; bad=1; echo "FAILED  $name"; how $code; tail -25 "$tmp/out" | sed 's/^/        /'; fi
    cat "$tmp/out" >>"$tmp/log"
done
# The boxes in which letters and files are read (docs/sandbox.md) are killed as fast as they start
for script in "$here"/reader/box/${BOX:-*}.txt; do
    name=reader/box/$(basename "$script" .txt)
    if (cd "$tmp" && timeout "${LIMIT:-180}" python3 "$here/reader/box/storm.py" "$program" "$script" "$tmp"/box/*.eml) >"$tmp/out" 2>&1 && ! grep -q "runtime error" "$tmp/out"; then echo "ok      $name"
    else code=$?; bad=1; echo "FAILED  $name"; how $code; tail -25 "$tmp/out" | sed 's/^/        /'; fi
done
# And on a system without room for another process
if command -v cc >/dev/null && cc -O1 -o "$tmp/less" "$here/less.c" 2>/dev/null; then
    if (cd "$tmp" && ASAN_OPTIONS="$ASAN_OPTIONS:detect_leaks=0" timeout "${LIMIT:-180}" ./less processes "$program" --demo --headless "$here/reader/less/processes.txt") >"$tmp/out" 2>&1; then echo "ok      reader/less/processes"
    else code=$?; bad=1; echo "FAILED  reader/less/processes"; how $code; tail -25 "$tmp/out" | sed 's/^/        /'; fi
else echo "skipped reader/less/processes: no compiler here"; fi
check() { if eval "$2"; then echo "ok      $1"; else bad=1; echo "FAILED  $1"; fi; }
pdf=$(sed -n 's/.*print: .*\/\([^/]*\)\/letter.pdf$/\1/p' "$tmp/log" | head -1); pdf=${pdf:+$tmp/seen/$pdf.pdf}
check "a plain link opens, a deceptive one only after asking" 'grep -q "open: .*gitgrove" "$tmp/log" && [ "$(grep -c "open: .*rioni" "$tmp/log")" = 1 ]'
check "a file opens from a private directory" 'grep -q "open: $tmp/run/fosta-open/.*svaneti-four-days.pdf" "$tmp/log" && [ "$(stat -c %a "$tmp/run/fosta-open")" = 700 ]'
check "four letters in windows and one in the main window come to rest" '[ "$(sed -n "/^four windows/,/ frames/s/.* \\([0-9]*\\) frames.*/\\1/p" "$tmp/log")" -le 3 ]'
moved() { sed -n "/^GIF $1/,/ frames/s/.* \\([0-9]*\\) frames.*/\\1/p" "$tmp/log"; }
frames="$(moved "in view")|$(moved "out of view")|$(moved "once at first")|$(moved "after its rounds")|$(moved "with reduced")"
check "a GIF moves in view, rests out of view, with reduced motion and after its rounds ($frames)" '[ "$(moved "in view")" -ge 2 ] && [ "$(moved "once at first")" -ge 1 ] && [ "$(moved "out of view")" = 0 ] && [ "$(moved "with reduced")" = 0 ] && [ "$(moved "after its rounds")" = 0 ]'
check "nothing that was opened or printed stays behind" '[ -z "$(ls -A "$tmp/run/fosta-open")" ]'
check "what goes to the printer does not say what it is about" 'grep -q "print: " "$tmp/log" && ! grep "print: " "$tmp/log" | grep -qv "/letter.pdf$"'
check "a PDF is ready for the printer" '[ -n "$pdf" ] && head -c 5 "$pdf" | grep -q %PDF-'
if command -v pdfinfo >/dev/null; then check "it has two A4 pages" 'pdfinfo "$pdf" | grep -q "^Pages: *2" && pdfinfo "$pdf" | grep -q A4'; fi
[ $bad = 0 ]
