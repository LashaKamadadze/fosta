#!/usr/bin/env bash
# The desktop names a proxy, and there is a way past it, which is watched: tests/app/live/proxy_past.py.
#   tests/app/proxy_past.sh [part of a test's name ...]      SAN, PROGRAM, SHOTS, KEEP: as in tests/app/server.sh
RUN=proxy_past.py exec "$(dirname "$0")/proxy_real.sh" "$@"
