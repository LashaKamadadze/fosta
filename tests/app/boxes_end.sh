#!/bin/sh
# The processes in which letters are read end with the letters: tests/app/boxes_end.sh [program]
exec python3 -B "$(dirname "$0")/boxes_end.py" "$@"
