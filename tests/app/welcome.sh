#!/bin/sh
# The first run, without --demo: an address, a server that is not there, the
# way back, and looking around first. Speaks to 127.0.0.1 only.
#   tests/app/welcome.sh [program] [directory for pictures]
here=$(cd "$(dirname "$0")" && pwd)
program=$(realpath "${1:-$here/../../build/fosta}")
shots=${2:-$(mktemp -d)}
"$program" --headless - <<END
expect "Welcome to Fosta"
expect "Your stamp"
shot $shots/welcome-1.png
type ana@exam
wait 70
shot $shots/welcome-2.png
type ple.com
wait 400
# by hand at once: nothing outside is asked where that server might be
click "Set up by hand"
expect "Your name"
expect "Server"
wait 300
key ctrl+a
type Ana Kapanadze
expect "Hello, Ana"
click "Server" text
type 127.0.0.1:1
# The password comes behind the server, and the user name behind that: who only knows the first two does not type the one into the other (882)
key tab
key tab
type not a real one
wait 300
shot $shots/welcome-3.png
click "Sign in"
wait 200
shot $shots/welcome-4.png
wait 4000
expect "Sign in"
expect "127.0.0.1 is there, but nothing answers"
shot $shots/welcome-5.png
click "Another address"
expect "Continue"
wait 300
click "Look around first"
expect "New letter"
absent "Continue"
wait 300
shot $shots/welcome-6.png
cmd settings
click "Accounts" tab
click "Add an account"
expect "Another account"
key esc
absent "Another account"
quit
END
ok=$?
# Beside the error, "Set up by hand" leads to the form. In a network of its own, which has nothing in it
if [ $ok = 0 ] && "$here/../stalwart/isolated.sh" true 2>/dev/null; then
    "$here/../stalwart/isolated.sh" "$program" --headless - <<END
type ana@example.invalid
key enter
wait 1500
expect "Try again"
click "Set up by hand"
wait 400
expect "Server"
expect "Your name"
absent "Try again"
quit
END
    ok=$?
fi
[ -n "$2" ] || rm -rf "$shots"
exit $ok
