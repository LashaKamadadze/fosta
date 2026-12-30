#!/usr/bin/env bash
# What was typed last, and what is not finished, at every way out of the program: endings.py, in the surroundings of closing.sh
# (Stalwart on this machine, a sway without a screen).   tests/app/endings.sh [part of a test's name ...]
case ${1:-} in */*) echo "needs a server, like server.sh; run it without a program"; exit 0 ;; esac
RUN=endings.py exec "$(dirname "$0")/closing.sh" "$@"
