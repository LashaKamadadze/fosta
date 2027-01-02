#!/usr/bin/env bash
# The desktop's proxy, asked of a real xdg-desktop-portal with GLib's resolver behind it, as GNOME has them: on a bus of its own, in a home of its own.
# Nothing of the desktop of whoever runs this is asked or touched.
#   tests/real_portal.sh [BUILD_DIR]     needs nix; some seconds
set -u
root=$(cd "$(dirname "$0")/.." && pwd); build=${1:-$root/build}; mkdir -p "$build"; cd "$root" || exit 1
get() { nix build --no-link --print-out-paths "nixpkgs#$1" 2>/dev/null | grep -v -e '-man$' -e '-doc$' | tail -1; }
portal=$(get xdg-desktop-portal)/libexec/xdg-desktop-portal net=$(get glib-networking) schemas=$(get gsettings-desktop-schemas) gdbus=$(get glib.bin)/bin/gdbus daemon=$(get dbus)/bin/dbus-daemon
for x in "$portal" "$gdbus" "$daemon"; do [ -x "$x" ] || { echo "FAILED $x is missing"; exit 1; }; done
gcc -std=gnu23 -O1 -g -Wall -Wextra -Wno-missing-field-initializers -Isrc -o "$build/real-portal" tests/real_portal.c $(head -1 tests/test_sys.c | sed "s,^// uses:,,; s, , src/,g") -lm -lpthread || exit 1
t=$(mktemp -d); pids=(); trap 'kill "${pids[@]}" 2>/dev/null; rm -rf "$t"' EXIT
mkdir -p "$t"/{home,run,config/glib-2.0/settings}; chmod 700 "$t/run"
cat > "$t/bus.conf" <<X
<busconfig><type>session</type><listen>unix:path=$t/bus</listen><policy context="default"><allow send_destination="*"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>
X
env -i PATH="$PATH" HOME="$t/home" "$daemon" --config-file="$t/bus.conf" --nofork & pids+=($!)
until [ -S "$t/bus" ]; do sleep .05; done
settings() { printf '%s\n' "$@" > "$t/config/glib-2.0/settings/new"; mv "$t/config/glib-2.0/settings/new" "$t/config/glib-2.0/settings/keyfile"; sleep .5; }
up() {
  env -i PATH="$PATH" HOME="$t/home" XDG_RUNTIME_DIR="$t/run" XDG_CONFIG_HOME="$t/config" XDG_CONFIG_DIRS="$t" XDG_DATA_HOME="$t/home" XDG_CACHE_HOME="$t/home" XDG_CURRENT_DESKTOP=GNOME DBUS_SESSION_BUS_ADDRESS="unix:path=$t/bus" \
    XDG_DATA_DIRS="$(echo "$schemas"/share/gsettings-schemas/*)" GIO_EXTRA_MODULES="$net/lib/gio/modules" GSETTINGS_BACKEND=keyfile "$portal" -v > "$t/log" 2>&1 & portal_pid=$!; pids+=("$portal_pid")
  for _ in $(seq 100); do env DBUS_SESSION_BUS_ADDRESS="unix:path=$t/bus" "$gdbus" introspect --session -d org.freedesktop.portal.Desktop -o /org/freedesktop/portal/desktop 2>/dev/null | grep -q ProxyResolver && return; sleep .1; done
  echo "FAILED the portal does not come up"; tail -5 "$t/log"; exit 1
}
coproc FOSTA { exec env HOME="$t/home" DBUS_SESSION_BUS_ADDRESS="unix:path=$t/bus" "$build/real-portal"; }
good=0 bad=0
says() { # what, the address, the answer
  local is; echo "$2" >&"${FOSTA[1]}"; read -r is <&"${FOSTA[0]}"; is=${is% }
  if [ "$is" = "$3" ]; then good=$((good + 1)); else bad=$((bad + 1)); echo "FAILED $1: $is, wanted: $3"; fi
}
mail=https://mail.example.org:443/ pics=http://pics.example.net:80/
says "nobody is there" $mail "?"
settings '[system/proxy]' "mode='none'"; up
says "none is set" $mail "direct://"
settings '[system/proxy]' "mode='manual'" "ignore-hosts=['*.example.net']" '[system/proxy/https]' "host='10.0.0.1'" 'port=3128' '[system/proxy/http]' "host='10.0.0.2'" 'port=3129'
says "set while both run" $mail "http://10.0.0.1:3128"
says "an exception" $pics "direct://"
says "plain http" http://other.example.org:80/ "http://10.0.0.2:3129"
settings '[system/proxy]' "mode='manual'" '[system/proxy/socks]' "host='10.0.0.3'" 'port=1080'
says "socks alone" $mail "socks5://10.0.0.3:1080 socks4a://10.0.0.3:1080 socks4://10.0.0.3:1080"
settings '[system/proxy]' "mode='auto'" "autoconfig-url='file:///nonexistent.pac'"
says "a script that nobody can run" $mail "no answer"
kill "$portal_pid"; wait "$portal_pid" 2>/dev/null
says "the portal is away" $mail "no answer"
settings '[system/proxy]' "mode='none'"; up
says "and there again" $mail "direct://"
# It sends no signal when these settings change: so http.c asks again by itself, before an open connection is used for more
echo "$good good, $bad bad"; [ $good = 9 ] && [ $bad = 0 ]
