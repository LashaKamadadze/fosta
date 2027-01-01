#!/usr/bin/env bash
# try.sh SERVER COMMAND...: starts servers/SERVER.sh in a network of its own, then the command with its env. KEEP=DIR keeps the directory
here=$(dirname "$(realpath "$0")"); s=$1; shift
export LIVE_DIR=${KEEP:-$(mktemp -d /tmp/fosta-app-XXXXXX)} HIDE_CHIP=1; mkdir -p "$LIVE_DIR"
export CYRUS=${CYRUS:-/nix/store/ir2bv5cs2rs6cq82y3230g17pq1qwyfk-cyrus-imapd-3.12.5} SASL=${SASL:-/nix/store/2kz2980xsqihxr9qz9qhg3kp1aic645i-cyrus-sasl-2.1.28} SASLBIN=${SASLBIN:-/nix/store/62h0yiq7m3jkwqhr6b1mcsmmcgnj646m-cyrus-sasl-2.1.28-bin}
export CADDY=${CADDY:-/nix/store/7fwiwpsk26d1bp618vf7xayya5f93q98-caddy-2.11.9/bin/caddy} JAVA=${JAVA:-/nix/store/77psbn5w0ws62cazv0955j6wsl0id0aq-openjdk-headless-21.0.13.1+2}
export STALWART=${STALWART:-/nix/store/kypss6jk10ml6qshm60qx3aijxx0qcm0-stalwart-0.15.5/bin/stalwart}
export HOME=$LIVE_DIR
"$here/../stalwart/isolated.sh" bash -c 'set -e; "$0/$1.sh" start "$LIVE_DIR/server"; set -a; . "$LIVE_DIR/server/env"; set +a; shift; exec "$@"' "$here" "$s" "$@"; code=$?
[ -n "${KEEP:-}" ] || rm -rf "${LIVE_DIR:?}"; exit $code
