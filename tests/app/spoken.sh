#!/bin/sh
# What a screen reader is told while the list, the sidebar and the search are used by keyboard, in a private
# desktop with an accessibility bus of its own (199, 201, 204): spoken.sh PROGRAM
here=$(cd "$(dirname "$0")" && pwd)
export PYTHONDONTWRITEBYTECODE=1
exec "$here/../sys_env.sh" nix shell nixpkgs#sway nixpkgs#wtype -c sh -c 'exec "$SYS_PYTHON" "$@"' - "$here/spoken.py" "$@"
