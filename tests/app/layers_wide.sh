#!/bin/sh
# The same as layers.sh in a wide window: tests/app/layers_wide.sh PROGRAM
exec "$(dirname "$0")/layers.sh" "${1:-$(dirname "$0")/../../build/fosta}" "1400 px"
