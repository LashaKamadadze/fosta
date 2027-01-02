#!/bin/sh
# The whole program in a private desktop: tests/app/desktop.sh PROGRAM [test ...]
#   STRICT=1: what waits for others fails too.  KEEP=1: leaves the directory with the logs
here=$(cd "$(dirname "$0")" && pwd)
export PYTHONDONTWRITEBYTECODE=1
exec "$here/../sys_env.sh" nix shell nixpkgs#sway nixpkgs#grim nixpkgs#wl-clipboard nixpkgs#cliphist nixpkgs#wtype -c sh -c 'exec "$SYS_PYTHON" "$@"' - "$here/desktop.py" "$@"
