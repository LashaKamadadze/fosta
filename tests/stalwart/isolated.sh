#!/usr/bin/env bash
# Runs a command in a network of its own that has loopback and nothing else, so
# that no test (nor the server, which likes to fetch updates) can reach anyone.
# Everything the command started dies with it.
# Names do not get out either: they would go through sockets in the file system, which no network
# namespace closes (nscd, on NixOS always; resolved; avahi, which asks the whole house; the system bus,
# which leads to both). So these directories are empty here, and a name is looked up in a hosts file of
# its own and then at 127.0.0.53, where tests/stalwart/dns.py answers if the test has started it.
# HIDE_CHIP=1: without the security chip of this machine. It takes 0.2 s for an answer and gives one at a time, so
# many tests side by side would stand in line for it, which nobody with one Fosta ever does.
exec unshare -rnpf --mount-proc --kill-child bash -c '
  set -e
  ip link set lo up
  for d in /run/nscd /var/run/nscd /run/systemd/resolve /run/avahi-daemon /run/dbus; do [ ! -d $d ] || mount -t tmpfs -o size=1m none $d; done
  own=$(mktemp -d); mount -t tmpfs -o size=1m none "$own"
  printf "127.0.0.1 localhost\n::1 localhost\n" >"$own/hosts"
  printf "nameserver 127.0.0.53\noptions timeout:1 attempts:1\n" >"$own/resolv.conf"
  sed "s/^hosts:.*/hosts: files dns/" /etc/nsswitch.conf >"$own/nsswitch.conf" 2>/dev/null || echo "hosts: files dns" >"$own/nsswitch.conf"
  for f in hosts resolv.conf nsswitch.conf; do
    at=$(readlink -m /etc/$f)
    if [ ! -e "$at" ]; then mkdir -p "$(dirname "$at")"; : >"$at"; fi # it lay in a directory that is empty now
    mount --bind "$own/$f" "$at"
  done
  if [ -n "${HIDE_CHIP:-}" ] && [ -e /dev/tpmrm0 ]; then : >"$own/no-chip"; mount --bind "$own/no-chip" /dev/tpmrm0; [ ! -c /dev/tpmrm0 ] || exit 98; fi
  umount -l "$own"; rmdir "$own" # the three stay where they were put
  for s in /run/nscd/socket /run/systemd/resolve/io.systemd.Resolve /run/avahi-daemon/socket /run/dbus/system_bus_socket; do
    [ ! -e $s ] || { echo "isolated.sh: names could still leave through $s; nothing was started" >&2; exit 97; }
  done
  set +e
  exec "$@"' isolated "$@"
