#!/usr/bin/env bash
# The welcome against a real Stalwart, in a network of its own: the server is
# found from the address alone, a wrong password is explained, the right one
# opens the inbox, a rule, a label and a vacation reply written in the settings
# arrive at the server, and the account is still there after a restart.
#   tests/app/sign_in.sh [program] [directory for pictures]
set -euo pipefail
cd "$(dirname "$0")/../.."
program=$(realpath "${1:-build/fosta}")
export STALWART=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
dir=$(mktemp -d /tmp/fosta-signin-XXXXXX)
trap 'rm -rf "$dir"' EXIT
shots=${2:-$dir}
export HOME=$dir/home FOSTA_HOME_OK=1 DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent
export XDG_CONFIG_HOME=$HOME/config XDG_DATA_HOME=$HOME/data XDG_CACHE_HOME=$HOME/cache
mkdir -p "$HOME" "$shots"
export FOSTA_PATIENCE=${FOSTA_PATIENCE:-10} # many programs share the machine
page="Get a code" one=
"$STALWART" --version 2>&1 | grep -qE '(^|v)1\.' && one=1 page="Open the sign-in page"
cat >"$dir/first.txt" <<END
expect "Welcome to Fosta"
type ana@example.org
key enter
# DNS names a server on another domain: it is shown before anybody has typed a password
expect "Is this your mail server?"
expect "localhost"
expect "Use this server"
wait 1000
shot $shots/sign-in-ask.png
# Enter takes the safe way: an empty field for the server
key enter
expect "Server"
expect "Your name"
wait 300
shot $shots/sign-in-by-hand.png
# Also when a click led there, and after a click on nothing: Enter never does nothing, and never takes the other one (412)
click "Find the server by itself"
expect "Is this your mail server?"
wait 1000
key enter
expect "Server"
absent "Is this your mail server?"
wait 500
click "Another address"
wait 300
click "Continue"
expect "Is this your mail server?"
wait 1000
click "Is this your mail server?" heading
wait 100
key enter
expect "Server"
absent "Is this your mail server?"
wait 500
click "Find the server by itself"
expect "Is this your mail server?"
wait 1000
# Who goes to the other button with Tab gets that one
key tab
key enter
# The server has a page of its own, so that is what is offered first: in the browser with 1.x, over a code with 0.15
expect "$page"
expect "Your name"
wait 300
shot $shots/sign-in-ways.png
click "Password" tab
click "Your name" text
type Ana Kapanadze
click "Password" password
type not my password
key enter
wait 3000
expect "The server does not know this name and password."
wait 300
shot $shots/sign-in-wrong.png
click "Password" password
key ctrl+a
type ana-secret
key enter
wait 300
shot $shots/sign-in-work.png
wait 3000
expect "Open the inbox"
wait 600
shot $shots/sign-in-done.png
click "Open the inbox"
wait 1500
expect "Beka, Hello from the server"
shot $shots/sign-in-inbox.png
# A new account has no mailboxes of its own: there is a line that makes one, not a heading over nothing (884)
expect "New mailbox" button
cmd settings
click "Accounts" tab
click "ana@example.org" button
expect "Connected"
expect "Ana Kapanadze <ana@example.org>"
wait 300
shot $shots/sign-in-account.png
click "Rules" tab
click "Add a rule"
click "Sender" text
type beka
click "Action" combobox
wait 200
click "Star" menuitem
wait 1200
click "Back"
click "Show the script"
wait 200
shot $shots/sign-in-rules.png
click "Automatic reply" tab
click "Text" text
type I am in the mountains.
click "Reply while I am away" switch
wait 2500
quit
END
if [ -n "$one" ]; then # by code after all, then stopped, then in the browser, where somebody signs in and allows it (below)
  way_in=$(cat <<END
click "Open the sign-in page"
expect "Open the page again"
wait 300
shot $shots/sign-in-browser.png
click "Use a code instead"
expect "Copy the code"
wait 300
shot $shots/sign-in-code.png
click "Cancel"
expect "Open the sign-in page"
click "Open the sign-in page"
expect "Open the page again"
wait 9000
END
)
else
  way_in=$(cat <<END
click "Get a code"
expect "Copy the code"
wait 300
shot $shots/sign-in-code.png
click "Cancel"
expect "Get a code"
click "Get a code"
expect "Copy the code"
wait 300
click "Open the page"
wait 7000
END
)
fi
cat >"$dir/second.txt" <<END
expect "Beka, Hello from the server"
cmd settings
click "Rules" tab
expect "star it"
# Another account, without a password: a code, confirmed on the server's page (below)
click "Accounts" tab
click "Add an account"
expect "Another account"
type beka@example.org
key enter
expect "Is this your mail server?"
wait 1000
click "Use this server"
$way_in
expect "Open the inbox"
wait 600
shot $shots/sign-in-code-done.png
click "Open the inbox"
cmd settings
click "Accounts" tab
expect "beka@example.org"
wait 1000
shot $shots/sign-in-two.png
quit
END
cat >"$dir/third.txt" <<END
wait 2500
cmd settings
click "Accounts" tab
expect "Add an account"
click "beka@example.org" button
wait 1500
expect "Connected"
quit
END
tests/stalwart/isolated.sh bash -c '
  set -e
  dir=$1 program=$2
  tests/stalwart/server.sh start "$dir/server"
  set -a; . "$dir/server/env"; set +a
  printf "From: Beka <beka@example.org>\r\nTo: ana@example.org\r\nSubject: Hello from the server\r\n\r\nIt works.\r\n" >"$dir/hello.eml"
  sed -i "s/^session.auth.*//" "$dir/hello.eml"
  tests/stalwart/deliver.sh ana@example.org "$dir/hello.eml"
  sleep 1
  "$program" --headless "$dir/first.txt"
  url=$URL user=ana:ana-secret
  id=$(curl -s -u $user $url/jmap/session | jq -r ".primaryAccounts[\"urn:ietf:params:jmap:mail\"]")
  ask() { curl -s -u $user -H "Content-Type: application/json" $url/jmap/ -d "{\"using\":[\"urn:ietf:params:jmap:core\",\"urn:ietf:params:jmap:mail\",\"urn:ietf:params:jmap:sieve\",\"urn:ietf:params:jmap:vacationresponse\"],\"methodCalls\":[[\"$1\",{\"accountId\":\"$id\",\"ids\":null},\"0\"]]}"; }
  ask SieveScript/get | jq -e ".methodResponses[0][1].list | map(select(.isActive)) | length > 0" >/dev/null || { echo "no active script on the server"; ask SieveScript/get; exit 1; }
# The reply stands in the script with the rules: a server runs one at a time
  blob=$(ask SieveScript/get | jq -r ".methodResponses[0][1].list | map(select(.isActive))[0].blobId")
  curl -s -u $user "$url/jmap/download/$id/$blob/script?accept=text/plain" >"$dir/script"
  grep -q "mountains" "$dir/script" && grep -q "vacation" "$dir/script" || { echo "no automatic reply in the script"; cat "$dir/script"; exit 1; }
  # Without a screen the page is only logged: confirm the code there, as a person would
  : >"$dir/log"
  ( for _ in $(seq 300); do
      if [ "$STALWART_IS" = 1 ]; then # the second time the page is opened
        at=$(sed -n "s/.*open: \(http.*\/login.*\)/\1/p" "$dir/log" | sed -n 2p)
        [ -n "$at" ] && exec python3 tests/stalwart/allow.py beka "$at" >"$dir/confirmed" 2>&1
        sleep 0.2
        continue
      fi
      code=$(sed -n "s/.*open: .*code=\([A-Za-z0-9-]*\).*/\1/p" "$dir/log" | tail -1)
      [ -n "$code" ] && exec curl -s -o "$dir/confirmed" -u beka:beka-secret $url/api/oauth -H "Content-Type: application/json" -d "{\"type\":\"device\",\"code\":\"$code\"}"
      sleep 0.2
    done ) &
  FOSTA_LOG=1 "$program" --headless "$dir/second.txt" 2>"$dir/log" || { tail -20 "$dir/log"; cat "$dir/confirmed"; exit 1; }
  "$program" --headless "$dir/third.txt"
  if grep -rq "ana-secret" "$HOME/config" "$HOME/cache"; then echo "the password lies in the settings or the cache"; exit 1; fi
' run "$dir" "$program"
echo ok
