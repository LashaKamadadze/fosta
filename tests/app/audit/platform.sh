#!/usr/bin/env bash
# Platform features in the assembled program, with a real keyboard, mouse, clipboard and
# input method in a private headless sway: platform.sh PROGRAM [scales keys pointer clipboard drop method windows rest]
# KEEP=1 leaves the pictures. "make" only makes what it needs, wl_input for others too; MADE=1: that is done.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); root=$(realpath "$here/../../..")
program=$(realpath "$1"); shift
B=$root/build/auditp/wl; mkdir -p "$B"; ln -sfn "$program" "$B/program"
cd "$root"
export PYTHONDONTWRITEBYTECODE=1
objs=$(ls src/base/base.c src/base/loop.c src/wl/*.c src/draw/*.c src/font/*.c | sed "s#^src/#$B/#;s#c\$#o#")
[ -n "${MADE:-}" ] || nix develop ~/.cache/fosta-dev -c sh -c "make -j4 -s B='$B' $(echo $objs) && gcc -std=gnu23 -O1 -Isrc -o '$B/wl_input' tests/tools/wl_input.c $(echo $objs) -lm -lpthread"
[ -s "$B/intl.xkb" ] || nix shell nixpkgs#libxkbcommon -c xkbcli compile-keymap --layout us,ge --variant intl, >"$B/intl.xkb"
[ "${1:-}" = make ] && exit 0
lab=$(nix build --impure --no-link --print-out-paths --file tests/tools/wl_lab.nix); . "$lab/env"; export PATH="$lab/bin:$PATH"
exec nix shell nixpkgs#{sway,weston,cage,labwc,wlr-randr,wtype,wlrctl,grim,wl-clipboard,python3} -c python3 "$here/platform.py" "$B" "$@"
