#!/usr/bin/env bash
# A throw-away Cyrus IMAP with JMAP on 127.0.0.1, for the live tests of Fosta. Only inside tests/stalwart/isolated.sh.
#   cyrus.sh start DIR | stop DIR      writes DIR/env as tests/stalwart/server.sh does
# Accounts: ana, beka, dato @example.org (their names are the whole addresses), password "<name>-secret".
set -euo pipefail
cmd=$1 dir=$2 here=$(dirname "$(realpath "$0")")
if [ "$cmd" = stop ]; then for f in pid relay.pid dns.pid trace.pid; do [ ! -f "$dir/$f" ] || kill "$(cat "$dir/$f")" 2>/dev/null || true; done; sleep 1; exit 0; fi
[ -z "$(ip route show default)$(ip -6 route show default)" ] || { echo "cyrus.sh: run me through isolated.sh" >&2; exit 1; }
me=$(getent passwd 1000 | cut -d: -f1) # Cyrus does not run as root, and we look like root here
c=$CYRUS sasl=$SASL saslbin=$SASLBIN
http=${HTTP_PORT:-18080} https=${HTTPS_PORT:-18443} smtp=${SMTP_PORT:-25}
export SASL_PATH=$sasl/lib/sasl2
mkdir -p "$dir"/{conf/socket,spool,search,sock,proc,meta,sieve}
. "$here/certs.sh"
cat >"$dir/imapd.conf" <<C
configdirectory: $dir/conf
partition-default: $dir/spool
defaultpartition: default
defaultsearchtier: t1
t1searchpartition-default: $dir/search
search_engine: xapian
sync_log: 1
sync_log_channels: squatter
proc_path: $dir/proc
cyrus_user: $me
servername: localhost
admins: admin
defaultdomain: example.org
virtdomains: userid
unixhierarchysep: 1
altnamespace: 1
sasl_pwcheck_method: auxprop
sasl_auxprop_plugin: sasldb
sasl_sasldb_path: $dir/sasldb2
sasl_mech_list: PLAIN LOGIN
allowplaintext: 1
httpmodules: ${MODULES:-jmap caldav carddav}
conversations: 1
conversations_db: twoskip
delete_mode: delayed
expunge_mode: delayed
autocreate_quota: 2000000
autocreate_inbox_folders: Sent | Drafts | Trash | Spam | Archive
xlist-Sent: Sent
xlist-Drafts: Drafts
xlist-Trash: Trash
xlist-Junk: Spam
xlist-Archive: Archive
lmtpsocket: $dir/sock/lmtp
idlesocket: $dir/sock/idle
notifysocket: $dir/sock/notify
smtp_backend: host
smtp_host: 127.0.0.1:$smtp
sievedir: $dir/sieve
tls_server_cert: $dir/cert.pem
tls_server_key: $dir/key.pem
jmap_pushpoll: 2s
jmap_nonstandard_extensions: ${NONSTANDARD:-0}
${MORE:-}
C
own=$https; [ -z "${TRACE:-}" ] || { own=$((https + 1)); python3 "$here/trace.py" "$https" "$http" "$dir" >"$dir/trace.log" 2>&1 & echo $! >"$dir/trace.pid"; }
cat >"$dir/cyrus.conf" <<C
START {
  recover cmd="ctl_cyrusdb -C $dir/imapd.conf -r"
  idled cmd="idled -C $dir/imapd.conf"
}
SERVICES {
  http cmd="httpd -C $dir/imapd.conf" listen="127.0.0.1:$http" prefork=2
  https cmd="httpd -s -C $dir/imapd.conf" listen="127.0.0.1:$own" prefork=2
  imap cmd="imapd -C $dir/imapd.conf" listen="127.0.0.1:18143" prefork=0
  lmtpunix cmd="lmtpd -a -C $dir/imapd.conf" listen="$dir/sock/lmtp" prefork=1
}
DAEMON {
  squatter cmd="squatter -C $dir/imapd.conf -R"
  alarm cmd="calalarmd -C $dir/imapd.conf"
}
EVENTS {
  checkpoint cmd="ctl_cyrusdb -C $dir/imapd.conf -c" period=30
}
C
if [ ! -f "$dir/sasldb2" ]; then
  for u in ana beka dato admin; do echo -n "$u-secret" | "$saslbin/bin/saslpasswd2" -p -c -f "$dir/sasldb2" -u example.org "$u"; echo -n "$u-secret" | "$saslbin/bin/saslpasswd2" -p -c -f "$dir/sasldb2" -u localhost "$u"; done
fi
# Its log goes into a file here, not into the journal of this machine
if [ ! -f "$dir/syslog.pid" ]; then # it stays when the server is stopped
python3 "$here/syslog.py" "$dir/sock/syslog" "$dir/syslog" & echo $! >"$dir/syslog.pid"
for _ in $(seq 50); do [ -S "$dir/sock/syslog" ] && break; sleep 0.1; done
log=$(readlink -m /dev/log); [ "$(stat -c %i "$log")" = "$(stat -c %i "$dir/sock/syslog")" ] || mount --bind "$dir/sock/syslog" "$log"
fi
python3 "$here/relay.py" "$smtp" "$dir/sock/lmtp" "$dir/relayed" >"$dir/relay.log" 2>&1 & echo $! >"$dir/relay.pid"
python3 "$here/../stalwart/dns.py" "$https" >"$dir/dns.log" 2>&1 & echo $! >"$dir/dns.pid"
setsid unshare --map-user=1000 --map-group="$(getent passwd 1000 | cut -d: -f4)" "$c/libexec/master" -C "$dir/imapd.conf" -M "$dir/cyrus.conf" -p "$dir/master.pid" >"$dir/out.log" 2>&1 & echo $! >"$dir/pid"
cat >"$dir/env" <<ENV
URL=http://127.0.0.1:$http
URLS=https://localhost:$https
SMTP=127.0.0.1:$smtp
DIR=$dir
SSL_CERT_FILE=$dir/ca.pem
STALWART_IS=0
SERVER_IS=cyrus
ENV
for _ in $(seq 100); do curl -s -o /dev/null "http://127.0.0.1:$http/jmap/" && break; sleep 0.1; done
# An INBOX comes into being with the first IMAP login
for u in ana beka dato; do curl -sS -u "$u@example.org:$u-secret" "imap://127.0.0.1:18143/" >"$dir/first-$u.log" 2>&1 || echo "cyrus.sh: $u cannot log in: $(cat "$dir/first-$u.log")" >&2; done
