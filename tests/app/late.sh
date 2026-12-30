#!/usr/bin/env bash
# The box that reads HTML hangs while somebody's own letters are open, against a real Stalwart: tests/app/live/late.py.
#   tests/app/late.sh [part of a test's name ...]      as tests/app/withdraw.sh
RUN=late.py exec "$(dirname "$0")/withdraw.sh" "$@"
