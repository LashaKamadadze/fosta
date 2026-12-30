# how STATUS: how a program ended, in words, for the line below FAILED. For scripts in bash and sh: . tests/tools/how.sh
how() {
  if [ "$1" -eq 124 ]; then echo "        it was stopped by the time limit"
  elif [ "$1" -gt 128 ] && [ "$1" -lt 193 ]; then echo "        IT CRASHED OR WAS STOPPED: signal $(($1 - 128)) $(kill -l $(($1 - 128)) 2>/dev/null)"
  else echo "        exit $1"; fi
}
