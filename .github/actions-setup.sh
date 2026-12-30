#!/usr/bin/env bash
# What a runner needs before tests/gate/run.sh: called by .github/actions/tools
#   actions-setup.sh          the settings of the machine, and the second server that the live tests meet
#   actions-setup.sh fetch    all tools of the tests as well, for the cache; every one from the nixpkgs of flake.lock
set -euo pipefail
# Ubuntu forbids programs a user namespace of their own; the sandbox and the network of the live tests need one
sudo sysctl -q -w kernel.apparmor_restrict_unprivileged_userns=0 || true
rev=$(jq -r '.nodes.nixpkgs.locked.rev' flake.lock)
nix registry add nixpkgs "github:NixOS/nixpkgs/$rev" # `nixpkgs#...` in the scripts is what flake.lock says
mkdir -p build/gate ~/.cache/fosta-dev; cp flake.nix flake.lock ~/.cache/fosta-dev/
if [ "$(uname -m)" = x86_64 ]; then
    one=~/.cache/fosta-tools/stalwart1; mkdir -p "${one%/*}"
    if [ ! -x "$one" ]; then
        curl -fsSL https://github.com/stalwartlabs/stalwart/releases/download/v1.3.2/stalwart-x86_64-unknown-linux-musl.tar.gz | tar -xz --no-same-owner -C "${one%/*}" stalwart
        install -m 755 "${one%/*}/stalwart" "$one"; rm "${one%/*}/stalwart"
    fi
    echo "55d7c2fdd601245bb8116914f3a6ec4ec4ba0d710b4e7f685763fdb9d9d066b6  $one" | sha256sum -c
    install -m 755 "$one" build/gate/stalwart1
fi
[ "${1:-}" = fetch ] || exit 0
nix develop ~/.cache/fosta-dev -c true
tests/sys_env.sh true
nix build --no-link nixpkgs#{sway,grim,rsync,python3,gnupg,openssl,clang,rsop,stalwart,libxkbcommon,libxkbcommon.dev,wtype}
nix build --impure --no-link -f tests/gate/tools.nix
nix build --no-link .#default
nix path-info --all -S >/dev/null; du -sh /nix/store
