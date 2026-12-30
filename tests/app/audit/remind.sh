#!/bin/sh
# The reminder of an event, remind.py, in a private desktop: tests/app/audit/remind.sh PROGRAM
here=$(cd "$(dirname "$0")/.." && pwd)
export PYTHONDONTWRITEBYTECODE=1
exec "$here/../sys_env.sh" nix shell nixpkgs#sway nixpkgs#grim -c sh -c 'exec "$SYS_PYTHON" "$@"' - "$here/audit/remind.py" "$@"
