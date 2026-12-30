#!/bin/sh
# Files in and out, files.py, in a private desktop: tests/app/audit/files.sh PROGRAM PICTURES (a directory)
here=$(cd "$(dirname "$0")/.." && pwd)
export PYTHONDONTWRITEBYTECODE=1
exec "$here/../sys_env.sh" nix shell nixpkgs#sway nixpkgs#grim -c sh -c 'exec "$SYS_PYTHON" "$@"' - "$here/audit/files.py" "$@"
