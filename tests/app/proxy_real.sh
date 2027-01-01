#!/usr/bin/env bash
# The whole program behind proxies that people really have, tinyproxy and squid, and nothing beside them: tests/app/live/proxy_real.py.
#   tests/app/proxy_real.sh [part of a test's name ...]      SAN, PROGRAM, SHOTS, KEEP: as in tests/app/server.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
get() { nix build --no-link --print-out-paths "nixpkgs#$1" 2>/dev/null | grep -v -e '-man$' -e '-doc$' | tail -1; }
export SYS_TINYPROXY=${SYS_TINYPROXY:-$(get tinyproxy)} SYS_SQUID=${SYS_SQUID:-$(get squid)}
SERVED_AS=mail.example.org HTTPS_PORT=443 RUN=${RUN:-proxy_real.py} exec tests/sys_env.sh tests/app/withdraw.sh "$@" # SYS_PYTHON has what the mock of the portal needs
