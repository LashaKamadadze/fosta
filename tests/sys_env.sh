#!/bin/sh
# Runs a command with everything the tests of src/sys can use, from nixpkgs:
#   nix develop ~/.cache/fosta-dev -c tests/sys_env.sh make T=sys test-one
#   nix develop ~/.cache/fosta-dev -c tests/sys_env.sh make T=a11y test-one
# What is set already stays (the gate finds everything once): a system that gets a new nixpkgs in the middle of a run changes nothing
[ -z "${SYS_PYTHON:-}" ] || [ ! -x "$SYS_PYTHON" ] || exec "$@"
get() { nix build --no-link --print-out-paths "nixpkgs#$1" 2>/dev/null | grep -v -e '-man$' -e '-doc$' | tail -1; }
SYS_PYTHON=$(nix build --impure --no-link --print-out-paths --expr \
    'with import (builtins.getFlake "nixpkgs") {}; python3.withPackages (p: [ p.dbus-next p.pygobject3 ])' 2>/dev/null)/bin/python3
SYS_KEYRING=$(get gnome-keyring)/bin/gnome-keyring-daemon
SYS_SECRET_TOOL=$(get libsecret)/bin/secret-tool
SYS_SWTPM=$(get swtpm)/bin/swtpm
SYS_KEEPASSXC=$(get keepassxc)/bin/keepassxc
SYS_ATSPI=$(get at-spi2-core)
SYS_TINYPROXY=$(get tinyproxy)
SYS_SQUID=$(get squid)
GI_TYPELIB_PATH=$SYS_ATSPI/lib/girepository-1.0:$(get glib.out)/lib/girepository-1.0:$(get gobject-introspection.out)/lib/girepository-1.0
export SYS_PYTHON SYS_KEYRING SYS_SECRET_TOOL SYS_SWTPM SYS_KEEPASSXC SYS_ATSPI SYS_TINYPROXY SYS_SQUID GI_TYPELIB_PATH
[ "$SYS_PYTHON" != /bin/python3 ] || { echo "sys_env.sh: nix gives no python; ask it yourself: nix build nixpkgs#python3" >&2; exit 1; }
PATH=$(get dbus)/bin:$PATH exec "$@"
