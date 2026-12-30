#!/usr/bin/env bash
# Fosta in a private sway without a screen, driven with a real pointer, touchpad and keyboard (real.py):
#   real.sh [program]      by default the newest of tests/tools/fresh.sh; KEEP=1 keeps the pictures
set -euo pipefail
cd "$(dirname "$0")/../../.."
program=$(realpath "${1:-$(tests/tools/fresh.sh)}")
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
gcc -std=gnu23 -O1 -Isrc -o "$B/wl_input" tests/tools/wl_input.c $(find build/qa/wl build/qa/base build/qa/draw build/qa/font -name '*.o') -lm -lpthread
FOSTA=$program nix shell nixpkgs#{sway,grim,dbus,python3} -c python3 tests/app/feel/real.py "$B"
