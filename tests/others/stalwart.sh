#!/usr/bin/env bash
# The usual one, for a comparison: stalwart.sh start|stop DIR
exec "$(dirname "$(realpath "$0")")/../stalwart/server.sh" "$@"
