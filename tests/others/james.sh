#!/usr/bin/env bash
# A throw-away Apache James (memory: everything is gone when it ends) on 127.0.0.1, Caddy with TLS before it. Only inside isolated.sh.
#   james.sh start DIR | stop DIR     TMAIL=1: linagora's TMail, which stands on it
# The program is the published container image unpacked into dl/james/root (see start.sh). Accounts as in tests/stalwart/server.sh.
set -euo pipefail
cmd=$1 dir=$2 here=$(dirname "$(realpath "$0")")
# It keeps all in memory: stop takes only its front away, so that the letters are there again after start
if [ "$cmd" = stop ]; then kill "$(cat "$dir/caddy.pid")" 2>/dev/null || true; sleep 1; exit 0; fi
[ -z "$(ip route show default)$(ip -6 route show default)" ] || { echo "james.sh: run me through isolated.sh" >&2; exit 1; }
image=${IMAGE:-$here/../../dl/james/root/root}; image=$(realpath "$image")
http=${HTTP_PORT:-18080} https=${HTTPS_PORT:-18443}
mkdir -p "$dir/run"; . "$here/certs.sh"
front() { if [ -n "${TRACE:-}" ]; then python3 "$here/trace.py" "$https" "$http" "$dir" >"$dir/trace.log" 2>&1 & else "$CADDY" run --config "$dir/Caddyfile" --adapter caddyfile >"$dir/caddy.log" 2>&1 & fi; echo $! >"$dir/caddy.pid"; }
if [ -f "$dir/pid" ] && kill -0 "$(cat "$dir/pid")" 2>/dev/null; then front; sleep 1; exit 0; fi
if [ ! -d "$dir/run/conf" ]; then
  cp -r "$image/conf" "$dir/run/conf"; chmod -R u+w "$dir/run/conf"
  for x in smtpserver imapserver managesieveserver pop3server; do [ ! -f "$dir/run/conf/$x.xml" ] || sed -i "s,0\.0\.0\.0:,127.0.0.1:," "$dir/run/conf/$x.xml"; done
  sed -i "s|^host=.*|host=127.0.0.1|" "$dir/run/conf/webadmin.properties"
  sed -i "s|/logs/|$dir/|" "$dir/run/conf/logback.xml"
  sed -i "s|^password.generate=true|password.generate=false|" "$dir/run/conf/webadmin.properties"
  sed -i "/^url.prefix/d;/^websocket.url.prefix/d;/^jmap.port/d" "$dir/run/conf/jmap.properties"
  printf '\njmap.port=%s\nurl.prefix=https://localhost:%s\nwebsocket.url.prefix=wss://localhost:%s\n%b\n' "$http" "$https" "$https" "${MORE:-}" >>"$dir/run/conf/jmap.properties"
  sed -i "s|<defaultDomain>localhost|<defaultDomain>example.org|" "$dir/run/conf/domainlist.xml"
  [ ! -e "$dir/run/conf/keystore" ] || mv "$dir/run/conf/keystore" "$dir/run/conf/keystore.theirs"
  sed -i "/^jwt\\./d;/^authentication.strategy/d;/^oidc/d" "$dir/run/conf/jmap.properties"
  "$JAVA/bin/keytool" -genkeypair -alias james -keyalg RSA -keysize 2048 -storetype PKCS12 -keystore "$dir/run/conf/keystore" -storepass james72laBalle -dname CN=localhost -validity 30 >"$dir/keytool.log" 2>&1
fi
sed "s|/root/|$image/|g" "$image/jib-classpath-file" >"$dir/classpath"
printf '{\n admin off\n auto_https off\n storage file_system %s/caddy\n}\nhttps://localhost:%s {\n bind 127.0.0.1\n tls %s/cert.pem %s/key.pem\n reverse_proxy 127.0.0.1:%s\n}\n' "$dir" "$https" "$dir" "$dir" "$http" >"$dir/Caddyfile"
front
python3 "$here/../stalwart/dns.py" "$https" >"$dir/dns.log" 2>&1 & echo $! >"$dir/dns.pid"
cd "$dir/run"
unshare -u bash -c 'hostname localhost 2>/dev/null || echo localhost >/proc/sys/kernel/hostname; exec "$@"' j "$JAVA/bin/java" -Xmx1500m -Dlogback.configurationFile="$dir/run/conf/logback.xml" -Dworking.directory="$dir/run/" -Dextra.props="$dir/run/conf/jvm.properties" -cp "@$dir/classpath" "$(cat "$image/jib-main-class-file")" >"$dir/out.log" 2>&1 & echo $! >"$dir/pid"
cat >"$dir/env" <<ENV
URL=http://127.0.0.1:$http
URLS=https://localhost:$https
SMTP=127.0.0.1:25
DIR=$dir
SSL_CERT_FILE=$dir/ca.pem
STALWART_IS=0
SERVER_IS=james
ENV
for _ in $(seq 600); do curl -fs -o /dev/null "http://127.0.0.1:8000/healthcheck" && break; kill -0 "$(cat "$dir/pid")" || { tail -30 "$dir/out.log" >&2; exit 1; }; sleep 0.2; done
api() { curl -sS -H "Content-Type: application/json" -X "$1" "http://127.0.0.1:8000/$2" ${3:+-d "$3"} -w ' %{http_code}\n'; }
{ api PUT domains/example.org; for u in ana beka dato; do api PUT "users/$u@example.org" "{\"password\":\"$u-secret\"}"
  for b in INBOX Sent Drafts Trash Outbox Archive Spam; do [ -n "${BARE:-}" ] || api PUT "users/$u@example.org/mailboxes/$b"; done; done; } >>"$dir/api.log" 2>&1
