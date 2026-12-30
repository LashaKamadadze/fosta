#!/usr/bin/env bash
# The program behind a proxy, as in an office: the name server knows nobody outside, and the only way out is a proxy that takes CONNECT, first an open
# one, then one that wants a name and a password. The server goes by a name that only the proxy knows. The account is set
# up from the address alone, letters arrive while the window is open, one is sent, and it all still works after a restart.
#   tests/app/proxy.sh [program] [directory for pictures]
set -euo pipefail
cd "$(dirname "$0")/../.."
program=$(realpath "${1:-build/fosta}")
export STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
dir=$(mktemp -d /tmp/fosta-proxy-XXXXXX)
[ -n "${KEEP:-}" ] && echo "in $dir" || trap 'rm -rf "$dir"' EXIT
shots=${2:-$dir}
export HOME=$dir/home FOSTA_HOME_OK=1 DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent
export XDG_CONFIG_HOME=$HOME/config XDG_DATA_HOME=$HOME/data XDG_CACHE_HOME=$HOME/cache SERVED_AS=mail.example.org
unset https_proxy HTTPS_PROXY http_proxy HTTP_PROXY all_proxy ALL_PROXY no_proxy NO_PROXY
mkdir -p "$HOME" "$shots"
# Without its password, and without any proxy: said in plain words
cat >"$dir/refused.txt" <<END
expect "Welcome to Fosta"
type ana@example.org
key enter
expect "The proxy 127.0.0.1 wants a name and password."
wait 300
shot $shots/proxy-refused.png
quit
END
cat >"$dir/in.txt" <<END
expect "Welcome to Fosta"
type ana@example.org
key enter
expect "Your name"
click "Password" tab
click "Your name" text
type Ana Kapanadze
click "Password" password
type ana-secret
key enter
wait 3000
shot $shots/proxy-in.png
expect "Open the inbox"
click "Open the inbox"
expect "Beka, First through the proxy"
wait 1500
shot $shots/proxy-first.png
wait 9000
# It came while the window was open: the news of it goes through the proxy too
expect "Beka, Second through the proxy"
shot $shots/proxy-inbox.png
key c
wait 500
type beka@example.org
key enter
key tab
type Out through the proxy
key tab
type It works.
key ctrl+enter
wait 14000
quit
END
cat >"$dir/again.txt" <<END
wait 3000
cmd settings
click "Accounts" tab
click "ana@example.org" button
expect "Connected"
quit
END
tests/stalwart/isolated.sh bash -c '
  set -e
  dir=$1 program=$2
  tests/stalwart/server.sh start "$dir/server"
  set -a; . "$dir/server/env"; set +a
  letter() { printf "From: Beka <beka@example.org>\r\nTo: ana@example.org\r\nSubject: %s through the proxy\r\n\r\nIt works.\r\n" "$1" >"$dir/$1.eml"; tests/stalwart/deliver.sh ana@example.org "$dir/$1.eml"; }
  to=${URLS##*:}; to=${HTTPS_PORT:-18443}
  python3 tests/app/proxy.py 3128 $to - "$dir/open.log" mail.example.org example.org >"$dir/open.up" &
  python3 tests/app/proxy.py 3129 $to "nino:p@ss word" "$dir/shut.log" mail.example.org example.org >"$dir/shut.up" &
  for f in open shut; do for _ in $(seq 100); do [ -s "$dir/$f.up" ] && break; sleep 0.05; done; done
  letter First
  HTTPS_PROXY=http://127.0.0.1:3129 "$program" --headless "$dir/refused.txt"
  for way in "open http://127.0.0.1:3128" "shut http://nino:p%40ss%20word@127.0.0.1:3129"; do
    name=${way%% *}
    rm -rf "$HOME"; mkdir -p "$HOME"
    ( for _ in $(seq 300); do grep -q "^200 " "$dir/$name.log" 2>/dev/null && break; sleep 0.1; done; sleep 14; letter Second ) &
    late=$!
    HTTPS_PROXY=${way#* } "$program" --headless "$dir/in.txt"
    wait $late
    HTTPS_PROXY=${way#* } "$program" --headless "$dir/again.txt"
    if grep -rq "p@ss word\|p%40ss" "$HOME"; then echo "the password of the proxy lies in the files"; exit 1; fi
    echo "$name: $(grep -c "^200 CONNECT mail.example.org:443" "$dir/$name.log") tunnels to the server"
  done
  for who in ana beka; do
    id=$(curl -s -u $who:$who-secret "$URL/jmap/session" | jq -r ".primaryAccounts[\"urn:ietf:params:jmap:mail\"]")
    curl -s -u $who:$who-secret -H "Content-Type: application/json" "$URL/jmap/" -d "{\"using\":[\"urn:ietf:params:jmap:core\",\"urn:ietf:params:jmap:mail\"],\"methodCalls\":[[\"Email/query\",{\"accountId\":\"$id\"},\"0\"],[\"Email/get\",{\"accountId\":\"$id\",\"#ids\":{\"resultOf\":\"0\",\"name\":\"Email/query\",\"path\":\"/ids\"},\"properties\":[\"subject\"]},\"1\"]]}" | jq -r ".methodResponses[1][1].list[].subject" >"$dir/$who.txt"
  done
  [ "$(grep -c "Out through the proxy" "$dir/beka.txt")" = 2 ] || { echo "beka did not get both letters:"; cat "$dir/beka.txt"; exit 1; }
  grep -v "^200 \|^407 " "$dir"/*.log | sort | uniq -c || true
' run "$dir" "$program"
echo ok
