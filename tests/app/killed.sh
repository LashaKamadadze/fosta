#!/usr/bin/env bash
# A letter over a kill -9 at every step of the way, before and after Encrypt, against a real Stalwart: tests/app/live/killed.py.
#   tests/app/killed.sh [part of a test's name ...]      SAN, PROGRAM, SHOTS, KEEP: as in tests/app/server.sh
RUN=killed.py exec "$(dirname "$0")/withdraw.sh" "$@"
