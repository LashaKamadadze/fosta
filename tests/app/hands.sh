#!/bin/sh
# The day beside the mail by finger, and a letter that leaves the window and comes back, in a real compositor (sway):
#   tests/app/hands.sh [PROGRAM]
set -e
cd "$(dirname "$0")/../.."
program=$(realpath "${1:-${FOSTA:-build/fosta}}")
export B="${B:-build/hands}"
mkdir -p "$B"
cp "$program" "$B/fosta.new" && mv "$B/fosta.new" "$B/fosta"
exec tests/tools/wl_session.sh desktop beside_touch drag_back drag_ctrl
