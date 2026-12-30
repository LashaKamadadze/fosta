#!/bin/sh
# The same letters in Chromium: html_chrome.sh chrome-binary out-dir file.html… (letters whose images are "cid:name")
chrome=$1; out=$2; shift 2
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
cp -r "$(dirname "$1")/img" "$tmp/"
for f; do
  n=$(basename "$f" .html)
  # Our reader's font and size stand in for the browser's defaults; 16 pixels of margin as in html_shot
  { sed -n 's/^\(<!DOCTYPE[^>]*>\).*/\1/Ip' "$f" | head -1; printf '%s' '<style>html{padding:16px;background:#fff}body{font-family:Inter;margin:0}</style>'
    sed 's/cid:/img\//g' "$f"; } > "$tmp/$n.html"
  for w in ${WIDTHS:-380 700 1000}; do
    "$chrome" --headless --no-sandbox --hide-scrollbars --disable-gpu --user-data-dir="$tmp/profile" --host-resolver-rules='MAP * ~NOTFOUND' \
      --window-size=$w,${HEIGHT:-1000} --screenshot="$out/$n.html-$w-chrome.png" "file://$tmp/$n.html" >/dev/null 2>&1
  done
done
