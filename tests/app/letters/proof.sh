#!/usr/bin/env bash
# Does net.sh see what it should? One letter with a picture on github.com, the host that Stalwart 1.x asks by itself:
# the run is good when Fosta asks nothing before it may, and bad when it does (a fault made on purpose).
#   STALWART=program tests/app/letters/proof.sh      PROGRAM as for net.sh; the logs go to build/letters/proof
set -euo pipefail
cd "$(dirname "$0")/../../.."
out=build/letters/proof; mkdir -p "$out/mail"; cp tests/html/real/picture-on-github.eml "$out/mail/"
export LETTERS=$PWD/$out/mail PERMIT="A picture on github"
bad=0
run() { # NAME WANTED: 0 good, 1 bad
  local is=0; "${@:3}" tests/app/letters/net.sh >"$out/$1.log" 2>&1 || is=1
  if [ $is = "$2" ]; then echo "ok      $1: $([ $is = 0 ] && echo good || echo red)"; else bad=1; echo "FAILED  $1, see $out/$1.log"; fi
}
run quiet 0 env -u FAULT
run fault 1 env FAULT=always
# red for the right reason: Fosta's own question, not a test that broke down
grep -qE 'HIT open 0 .*name github\.com 1 by (driver|fosta)' "$out/fault.log" || { bad=1; echo "FAILED  fault: red, but not for a question of Fosta's"; }
grep -E "^left out|^of them" "$out/quiet.log"
exit $bad
