#!/usr/bin/env bash
# The Wayland back end in real compositors, without a screen.
#   tests/tools/wl_session.sh [sway|weston|cage ...]        our window alone (wl_session.py)
#   tests/tools/wl_session.sh desktop [gtk|qt|touch|...]    beside other programs (wl_desktop.py)
#   SAN=1: with the sanitizers. WRAP="valgrind -q --error-exitcode=9 --leak-check=full": under valgrind
#   KEEP=1: keeps the pictures. The tests app, app_bar and app_touch need $B/fosta.
set -e
cd "$(dirname "$0")/../.."
B=${B:-build/wl}
flags="-std=gnu23 -O1 -g -Wall -Wextra -Wno-missing-field-initializers -Isrc"
[ -n "$SAN" ] && flags="$flags -fsanitize=address,undefined"
objs=$(ls src/base/base.c src/base/loop.c src/wl/*.c src/draw/*.c src/font/*.c | sed "s#^src/#$B/#;s#c\$#o#")
make -j4 -s B="$B" SAN="$SAN" $objs
for t in wl_demo wl_input; do gcc $flags -o "$B/$t" "tests/tools/$t.c" $objs -lm -lpthread; done
script=wl_session.py
if [ "$1" = desktop ]; then
  shift
  script=wl_desktop.py
  lab=$(nix build --impure --no-link --print-out-paths --file tests/tools/wl_lab.nix)
  . "$lab/env"
  export PATH="$lab/bin:$PATH"
fi
exec nix shell nixpkgs#{sway,weston,cage,labwc,wlr-randr,wtype,wlrctl,grim,wl-clipboard,python3} -c python3 "tests/tools/$script" "$B" "$@"
