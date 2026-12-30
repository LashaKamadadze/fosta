#!/usr/bin/env bash
# A throw-away Stalwart on 127.0.0.1. Only runs inside isolated.sh: at its first
# start Stalwart wants to download things, and tests must not reach the network.
#   server.sh start DIR   prints nothing; writes DIR/env (URL, SMTP, PID) and DIR/ca.pem
#   server.sh stop DIR
# CADDY=program: with 1.x, a Caddy in front of it.
# SERVED_AS=name: what it is called on the outside, at port 443 (see tests/app/proxy.sh); no name server here knows it.
# STALWART names the program: 0.15 (from nixpkgs, when nothing is said) or 1.x. The version decides how it is set up.
# Accounts: ana, beka, dato, big, each @example.org (Stalwart wants a real suffix), password "<name>-secret".
set -euo pipefail
cmd=$1 dir=$2
if [ "$cmd" = stop ]; then
  [ -f "$dir/pid" ] && kill "$(cat "$dir/pid")" 2>/dev/null || true
  [ -f "$dir/dns.pid" ] && kill "$(cat "$dir/dns.pid")" 2>/dev/null || true
  [ -f "$dir/caddy.pid" ] && kill "$(cat "$dir/caddy.pid")" 2>/dev/null || true
  for _ in $(seq 50); do kill -0 "$(cat "$dir/pid" 2>/dev/null)" 2>/dev/null || break; sleep 0.1; done
  rm -f "$dir/pid" "$dir/dns.pid" "$dir/caddy.pid"
  exit 0
fi
if [ -n "$(ip route show default)$(ip -6 route show default)" ]; then
  echo "server.sh: there is a way out to the network here; run me through isolated.sh" >&2
  exit 1
fi
stalwart=${STALWART:-$(nix build --no-link --print-out-paths nixpkgs#stalwart 2>/dev/null)/bin/stalwart}
http=${HTTP_PORT:-18080} https=${HTTPS_PORT:-18443} smtp=${SMTP_PORT:-25}
mkdir -p "$dir/data"
printf 'version.spam-filter = "0"\n' > "$dir/spam-filter.toml"
: > "$dir/webadmin.zip"
if [ ! -f "$dir/ca.pem" ]; then
  openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 30 -subj "/CN=Fosta test CA" \
    -addext basicConstraints=critical,CA:TRUE -addext keyUsage=critical,keyCertSign -keyout "$dir/ca.key" -out "$dir/ca.pem" 2>/dev/null
  openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj "/CN=localhost" -keyout "$dir/key.pem" -out "$dir/csr.pem" 2>/dev/null
  openssl x509 -req -in "$dir/csr.pem" -CA "$dir/ca.pem" -CAkey "$dir/ca.key" -CAcreateserial -days 30 -out "$dir/cert.pem" \
    -extfile <(printf 'subjectAltName=DNS:localhost,IP:127.0.0.1%s\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n' "${SERVED_AS:+,DNS:$SERVED_AS,DNS:example.org}") 2>/dev/null
fi
users="ana beka dato big"
# ── Stalwart 1.x ────────────────────────────────────────────────
# Its file names only the database; everything else is set over JMAP (one.py), the listeners in recovery mode
if "$stalwart" --version 2>&1 | grep -qE '(^|v)1\.'; then
  echo "{\"@type\":\"RocksDb\",\"path\":\"$dir/data\"}" >"$dir/config.json"
  export STALWART_RECOVERY_ADMIN=admin:admin-secret STALWART_PUBLIC_URL=https://${SERVED_AS:-localhost:$https}
  python3 "$(dirname "$0")/dns.py" "$https" >"$dir/dns.log" 2>&1 &
  echo $! > "$dir/dns.pid"
  if [ -n "${CADDY:-}" ]; then # as many people run it: Caddy has the certificate and the port, the server speaks plainly behind it
    printf '{\n admin off\n auto_https off\n storage file_system %s/caddy\n}\nhttps://localhost:%s {\n bind 127.0.0.1\n tls %s/cert.pem %s/key.pem\n reverse_proxy 127.0.0.1:%s\n}\n' "$dir" "$https" "$dir" "$dir" "$http" >"$dir/Caddyfile"
    "$CADDY" run --config "$dir/Caddyfile" --adapter caddyfile >"$dir/caddy.log" 2>&1 &
    echo $! > "$dir/caddy.pid"
    https=$((https + 1))
  fi
  is_up() { for _ in $(seq 200); do curl -fs -o /dev/null "$1/healthz/live" && return; sleep 0.1; done; echo "server.sh: it does not start: $(tail -c 600 "$dir/out.log")" >&2; exit 1; }
  if [ ! -f "$dir/ready" ]; then
    STALWART_RECOVERY_MODE=1 STALWART_RECOVERY_MODE_BIND=127.0.0.1 STALWART_RECOVERY_MODE_PORT=18089 "$stalwart" --config "$dir/config.json" >"$dir/out.log" 2>&1 &
    first=$!
    is_up http://127.0.0.1:18089
    python3 "$(dirname "$0")/one.py" "$dir" http://127.0.0.1:18089 "$http" "$https" "$smtp" >>"$dir/api.log"
    kill $first; wait $first || true
  fi
  "$stalwart" --config "$dir/config.json" >>"$dir/out.log" 2>&1 &
  echo $! > "$dir/pid"
  cat > "$dir/env" <<ENV
URL=http://127.0.0.1:$http
URLS=$STALWART_PUBLIC_URL
SMTP=127.0.0.1:$smtp
DIR=$dir
SSL_CERT_FILE=$dir/ca.pem
STALWART_IS=1
ENV
  is_up "http://127.0.0.1:$http"
  if [ ! -f "$dir/ready" ]; then
    python3 "$(dirname "$0")/one.py" accounts "http://127.0.0.1:$http" $users >>"$dir/api.log"
    touch "$dir/ready"
  fi
  exit 0
fi
# ── Stalwart 0.15 ───────────────────────────────────────────────
called=${SERVED_AS:+"http.url = \"'https://$SERVED_AS'\""}
cat > "$dir/config.toml" <<TOML
server.hostname = "${SERVED_AS:-localhost}"
$called
server.listener.http = { bind = ["127.0.0.1:$http"], protocol = "http" }
server.listener.https = { bind = ["127.0.0.1:$https"], protocol = "http", tls.implicit = true }
server.listener.smtp = { bind = ["127.0.0.1:$smtp"], protocol = "smtp" }
certificate.default = { cert = "%{file:$dir/cert.pem}%", private-key = "%{file:$dir/key.pem}%", default = true }
store.db = { type = "rocksdb", path = "$dir/data" }
storage = { data = "db", blob = "db", fts = "db", lookup = "db", directory = "internal" }
directory.internal = { type = "internal", store = "db" }
authentication.fallback-admin = { user = "admin", secret = "admin-secret" }
tracer.log = { type = "log", level = "${STALWART_LOG:-info}", path = "$dir", prefix = "stalwart", rotate = "never", ansi = false, enable = true }
# A test hammers one server from one address: no limits, no spam filter, nothing fetched from outside
http.rate-limit = { account = false, anonymous = false }
jmap.rate-limit = false
jmap.event-source.throttle = "50ms"
jmap.push.throttle = "50ms"
server.fail2ban = { authentication = false, abuse = false, scan = false }
spam-filter.enable = false
spam-filter.auto-update = false
spam-filter.pyzor = { enable = false, host = "127.0.0.1", port = 24441 } # else it looks up public.pyzor.org, and refuses every reload when it cannot
spam-filter.resource = "file://$dir/spam-filter.toml"
webadmin.auto-update = false
webadmin.resource = "file://$dir/webadmin.zip"
webadmin.path = "$dir/webadmin"
session.throttle.enable = false
queue.limiter.inbound.sender = { key = ["sender_domain", "rcpt"], rate = "100000/1s", enable = true } # else 25 letters an hour from one to another
queue.limiter.inbound.ip = { key = "remote_ip", rate = "100000/1s", enable = true }
TOML
python3 "$(dirname "$0")/dns.py" "$https" >"$dir/dns.log" 2>&1 &
echo $! > "$dir/dns.pid"
"$stalwart" --config "$dir/config.toml" >"$dir/out.log" 2>&1 &
echo $! > "$dir/pid"
cat > "$dir/env" <<ENV
URL=http://127.0.0.1:$http
URLS=https://${SERVED_AS:-localhost:$https}
SMTP=127.0.0.1:$smtp
DIR=$dir
SSL_CERT_FILE=$dir/ca.pem
STALWART_IS=0
ENV
for _ in $(seq 100); do curl -fs "http://127.0.0.1:$http/healthz/live" >/dev/null && break; sleep 0.1; done
api() { curl -sS -u admin:admin-secret -H 'Content-Type: application/json' -X "$1" "http://127.0.0.1:$http/api/$2" ${3:+-d "$3"}; }
# 25 letters an hour from one sender is what it writes into its database at every start where nothing stands, over any file
api POST settings '[{"type":"clear","prefix":"queue.limiter.inbound."}]' >>"$dir/api.log"
reload() { # settings that are not taken must not go unnoticed: the tests would run into limits they do not know of
  local said; said=$(api GET reload); echo "$said" >>"$dir/api.log"
  case $said in *'"errors":{}'*) ;; *) echo "server.sh: the server did not take its settings: $said" >&2; exit 1 ;; esac
}
[ ! -f "$dir/ready" ] || reload
if [ ! -f "$dir/ready" ]; then
  # Others may be looked up (for free and busy); tokens run out while the test looks on
  api POST settings '[{"type":"insert","prefix":null,"values":[["sharing.allow-directory-query","true"],["oauth.expiry.token","12s"]],"assert_empty":false}]' >>"$dir/api.log"
  reload
  api POST principal '{"type":"domain","name":"example.org","description":"test","quota":0,"secrets":[],"emails":[],"urls":[],"memberOf":[],"roles":[],"lists":[],"members":[],"enabledPermissions":[],"disabledPermissions":[],"externalMembers":[]}' >>"$dir/api.log"
  for u in $users; do
    api POST principal "{\"type\":\"individual\",\"name\":\"$u\",\"description\":\"${u^} Test\",\"quota\":2000000000,\"secrets\":[\"$u-secret\"],\"emails\":[\"$u@example.org\"],\"urls\":[],\"memberOf\":[],\"roles\":[\"user\"],\"lists\":[],\"members\":[],\"enabledPermissions\":[],\"disabledPermissions\":[],\"externalMembers\":[]}" >>"$dir/api.log"
  done
  touch "$dir/ready"
fi
