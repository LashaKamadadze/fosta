#!/usr/bin/env bash
# What a runner needs before tests/gate/run.sh: called by the workflows
set -euo pipefail
# Ubuntu forbids programs a user namespace of their own; the sandbox and the network of the live tests need one
sudo sysctl -q -w kernel.apparmor_restrict_unprivileged_userns=0 || true
rev=$(jq -r '.nodes.nixpkgs.locked.rev' flake.lock)
nix registry add nixpkgs "github:NixOS/nixpkgs/$rev" # `nixpkgs#...` in the scripts is what flake.lock says
if [ "${1:-}" = stalwart ]; then # the second server that the live tests meet
    mkdir -p build/gate; cd build/gate
    curl -fsSL -o stalwart.tar.gz https://github.com/stalwartlabs/stalwart/releases/download/v1.3.2/stalwart-x86_64-unknown-linux-musl.tar.gz
    tar -xzf stalwart.tar.gz --no-same-owner stalwart; rm stalwart.tar.gz
    echo "55d7c2fdd601245bb8116914f3a6ec4ec4ba0d710b4e7f685763fdb9d9d066b6  stalwart" | sha256sum -c
    mv stalwart stalwart1
fi
