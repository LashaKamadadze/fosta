#!/usr/bin/env bash
# Two servers in one network: BESIDE (cyrus or james) as always, and a Stalwart at other ports. beside.sh start DIR | stop DIR
set -euo pipefail
here=$(dirname "$(realpath "$0")")
"$here/$BESIDE.sh" "$1" "$2"; [ "$1" = start ] || exit 0
HTTP_PORT=18180 HTTPS_PORT=18543 SMTP_PORT=2526 "$here/../stalwart/server.sh" start "$2/stalwart"
cat "$2/ca.pem" "$2/stalwart/ca.pem" >"$2/both.pem"
sed -i "s|^SSL_CERT_FILE=.*|SSL_CERT_FILE=$2/both.pem|" "$2/env"; echo "URL2=http://127.0.0.1:18180" >>"$2/env"
