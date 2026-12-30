#!/usr/bin/env bash
# An account is removed, the first one or all of them, while something is open that belongs to it: a list, a menu, a question, a form,
# a letter being written. Nothing may fall over, neither then nor with what is typed next.
#   tests/app/last_account.sh [program] [part of a name ...]
set -euo pipefail
cd "$(dirname "$0")/../.."
program=$(realpath "${1:-build/fosta}"); [ $# -gt 0 ] && shift
dir=$(mktemp -d /tmp/fosta-last-XXXXXX); trap 'rm -rf "$dir"' EXIT
hour=$(date -u +%H); export TZ="${TZ:-XXX-$(( (39 - 1$hour + 100) % 24 ))}" # the afternoon, as in run.sh
bad=0 n=0
while IFS='|' read -r name open; do
    [ -n "$name" ] || continue
    if [ $# -gt 0 ]; then wanted=; for w in "$@"; do [[ $name == *"$w"* ]] && wanted=1; done; [ -n "$wanted" ] || continue; fi
    for which in first all; do
        { printf 'wait 150\n'; tr ';' '\n' <<<"$open" | sed 's/^ *//'; printf 'wait 100\nforget %s\n' "$which"
          [ "$which" = all ] && [[ $name == list* ]] && printf 'never "Move to"\nnever "Copy to"\nnever "Label" searchbox\nnever "Pick a date"\nnever "Snooze until"\n'
          printf 'type xq\nwait 60\nkey enter\nwait 100\nkey down enter\nkey ctrl+enter\nwait 100\nkey tab enter\nwait 60\nkey ctrl+z\nkey esc\nkey esc\nkey c\nwait 60\nkey ctrl+k\ntype arch\nkey enter\nkey esc\nwait 100\n'; } >"$dir/script"
        n=$((n + 1))
        if ! out=$(cd "$dir" && timeout 60 "$program" --demo --headless "$dir/script" 2>&1); then
            bad=$((bad + 1)); echo "FAILED  $name, $which"; tail -25 <<<"$out" | sed 's/^/        /'
        elif grep -q 'Sanitizer\|runtime error' <<<"$out"; then
            bad=$((bad + 1)); echo "FAILED  $name, $which"; grep -m1 -A25 'Sanitizer\|runtime error' <<<"$out" | sed 's/^/        /'
        fi
    done
done <<'LIST'
list: move|click "Nino, me"; key v
list: move, a new one|click "Nino, me"; key v; type Brandnew
list: copy|click "Nino, me"; key shift+v
list: label|click "Nino, me"; key l
list: snooze|click "Nino, me"; key b
list: snooze, a date|click "Nino, me"; key b; wait 200; click "Pick a date" menuitem
several chosen|key j; key x; key j; key x
menu of a letter|rclick "Nino, me"
menu of a mailbox|rclick "House" treeitem
menu: sort|click "Sort"
menu: filter|click "Filter"
menu: more|click "Nino, me"; wait 200; click "More" button
renaming a mailbox|rclick "House" treeitem; click "Rename" menuitem
commands|key ctrl+k; type arch
search|key /; type from:nino
question: delete for good|click "Nino, me"; cmd delete-forever
question: the trash|click "Trash" treeitem; click "Empty the trash" button
question: a mailbox|rclick "House" treeitem; click "Delete" menuitem
a letter in a window|click "Nino, me"; cmd new-window
writing|cmd compose; wait 400; type nino
writing: from|cmd compose; wait 400; click "From" button
writing: an address of its own|cmd compose; wait 400; click "From" button; wait 200; click "shop"; type xy
writing: answer|click "Nino, me"; key r; type Hello
event|cmd go-calendar; cmd new-event; type Dinner
event: open|cmd go-calendar; wait 200; key c; wait 200; type Choir today 14:00; key enter; wait 400; click "Choir" event
calendar|cmd go-calendar; key m
contact|cmd go-contacts; click "Nino Beridze" listitem
contact, new|cmd new-contact; type Somebody
contacts: groups|cmd go-contacts; click "Groups" button
settings: an account|cmd settings; click "Accounts" tab; wait 200; click "mariam@kobalia.example"
settings: signature|cmd settings; click "Accounts" tab; wait 200; click "mariam@kobalia.example"; wait 200; click "Edit"; wait 200; click "Signature" text
settings: a rule|cmd settings; click "Rules" tab; click "Add a rule"
settings: a rule, the mailbox|cmd settings; click "Rules" tab; click "Add a rule"; wait 200; click "Choose a mailbox"
settings: away|cmd settings; click "Automatic reply" tab
settings: templates|cmd settings; click "Templates" tab; click "Add a template" button
settings: privacy|cmd settings; click "Privacy" tab
settings: about|cmd settings; click "About" tab
settings: notifications|cmd settings; click "Notifications" tab
LIST
echo "$n runs, $bad bad"
[ "$bad" = 0 ]
