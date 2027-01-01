"""A private desktop for the whole program: headless sway, a bus of its own with
the mock tray, notifications and portal of tests/sys_mock.py, and the
accessibility bus, through which the window is read and used as a screen reader
does. Nothing of the user's session is seen or touched. See desktop.sh."""
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

import gi
gi.require_version('Gio', '2.0')
from gi.repository import Gio, GLib

HERE = os.path.dirname(os.path.abspath(__file__))
A11Y = 'org.a11y.atspi.'


class Failed(Exception):
    pass


def until(fn, seconds=8, what=''):
    """Waits for fn to give something true, and gives that back"""
    end = time.time() + seconds
    while True:
        r = fn()
        if r:
            return r
        if time.time() > end:
            raise Failed('not in time: ' + what)
        time.sleep(0.05)


class Ours(subprocess.Popen):
    """A program of which one knows afterwards whether it ended by itself"""
    asked = False

    def send_signal(self, sig):
        self.asked = True
        super().send_signal(sig)


class Desk:
    def __init__(self, program, activation=False):
        self.program = os.path.abspath(program)
        self.dir = tempfile.mkdtemp(prefix='fosta-desk-')
        self.running = []
        env = {k: v for k, v in os.environ.items() if not k.startswith(('XDG_', 'DBUS_', 'WAYLAND_', 'DISPLAY', 'SWAY', 'HYPR', 'QT_', 'GTK_', 'FOSTA_', 'LC_'))}
        for k, d in (('HOME', 'home'), ('XDG_CONFIG_HOME', 'config'), ('XDG_DATA_HOME', 'data'), ('XDG_CACHE_HOME', 'cache'), ('XDG_RUNTIME_DIR', 'run')):
            env[k] = self.path(d)
            os.makedirs(env[k], 0o700)
        os.makedirs(self.path('bin'))
        os.makedirs(self.path('services'))
        # A fake xdg-open, so that nothing opens anywhere; and the program under its own name
        with open(self.path('bin/xdg-open'), 'w') as f:
            f.write('#!/bin/sh\necho "$@" >>%s\n' % self.path('opened'))
        os.chmod(self.path('bin/xdg-open'), 0o755)
        env.update(PATH=self.path('bin') + ':' + os.path.dirname(self.program) + ':' + env['PATH'], LANG='C.UTF-8', GSETTINGS_BACKEND='memory',
                   ATSPI_DBUS_IMPLEMENTATION='dbus-daemon', WLR_BACKENDS='headless', WLR_LIBINPUT_NO_DEVICES='1', WLR_RENDERER='pixman')
        self.env = env
        if activation:  # as if installed
            with open(self.path('services/ge.fosta.Mail.service'), 'w') as f:
                f.write(open(os.path.join(HERE, '../../packaging/ge.fosta.Mail.service')).read().replace('@bindir@', os.path.dirname(self.program)))
        self.sway()
        self.bus()

    def path(self, name):
        return os.path.join(self.dir, name)

    def start(self, args, log):
        p = subprocess.Popen(args, env=self.env, stdin=subprocess.DEVNULL, stdout=open(self.path(log), 'a'), stderr=subprocess.STDOUT, start_new_session=True, cwd=self.path('home'))
        self.running.append(p)
        return p

    def sway(self):
        with open(self.path('sway.conf'), 'w') as f:
            f.write('output HEADLESS-1 resolution 1280x860\nxwayland disable\ndefault_border none\nfocus_on_window_activation focus\n')
        self.start(['sway', '-c', self.path('sway.conf')], 'sway.log')
        names = lambda p: [n for n in os.listdir(self.path('run')) if n.startswith(p) and not n.endswith('.lock')]
        until(lambda: names('wayland-') and names('sway-ipc'), 10, 'sway')
        self.env['WAYLAND_DISPLAY'] = names('wayland-')[0]
        self.env['SWAYSOCK'] = self.path('run/' + names('sway-ipc')[0])

    def bus(self):
        address = 'unix:path=' + self.path('bus')
        with open(self.path('bus.conf'), 'w') as f:
            f.write('<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">'
                    '<busconfig><type>session</type><listen>%s</listen><auth>EXTERNAL</auth><servicedir>%s</servicedir><policy context="default">'
                    '<allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>' % (address, self.path('services')))
        self.env['DBUS_SESSION_BUS_ADDRESS'] = self.env['DBUS_SYSTEM_BUS_ADDRESS'] = address
        self.start(['dbus-daemon', '--config-file=' + self.path('bus.conf'), '--nofork'], 'bus.log')
        until(lambda: os.path.exists(self.path('bus')), 5, 'the bus')
        self.start([sys.executable, os.path.join(HERE, '../sys_mock.py')], 'mock.log')
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION

        def connect():  # the socket is there a moment before anybody listens
            try:
                return Gio.DBusConnection.new_for_address_sync(address, flags, None, None)
            except GLib.Error:
                return None
        self.session = until(connect, 5, 'the bus to listen')
        self.start([os.environ['SYS_ATSPI'] + '/libexec/at-spi-bus-launcher', '--launch-immediately'], 'atspi.log')
        until(lambda: self.has('test.Mock') and self.has('org.a11y.Bus'), 8, 'the mock desktop')
        self.call(self.session, 'org.a11y.Bus', '/org/a11y/bus', 'org.freedesktop.DBus.Properties', 'Set', GLib.Variant('(ssv)', ('org.a11y.Status', 'IsEnabled', GLib.Variant('b', True))))
        a = self.call(self.session, 'org.a11y.Bus', '/org/a11y/bus', 'org.a11y.Bus', 'GetAddress')[0]
        self.access = Gio.DBusConnection.new_for_address_sync(a, flags, None, None)
        self.call(self.access, 'org.freedesktop.DBus', '/', 'org.freedesktop.DBus', 'StartServiceByName', GLib.Variant('(su)', ('org.a11y.atspi.Registry', 0)))

    @staticmethod
    def call(bus, dest, path, iface, member, args=None):
        return bus.call_sync(dest, path, iface, member, args, None, Gio.DBusCallFlags.NONE, 10000, None).unpack()

    def has(self, name):
        return self.call(self.session, 'org.freedesktop.DBus', '/', 'org.freedesktop.DBus', 'NameHasOwner', GLib.Variant('(s)', (name,)))[0]

    def ask(self, what):
        """Evaluates an expression in the mock desktop"""
        return self.call(self.session, 'test.Mock', '/test', 'test.Mock', 'Ask', GLib.Variant('(s)', (what,)))[0]

    # ── The program ──
    def fosta(self, *args, **more):
        env = dict(self.env, FOSTA_LOG='1', **more)
        p = Ours([self.program, *args], env=env, stdin=subprocess.DEVNULL, stdout=open(self.path('fosta.log'), 'a'), stderr=subprocess.STDOUT, start_new_session=True,
                             cwd=self.path('home'))
        self.running.append(p)
        return p

    def windows(self):
        """The titles of the program's windows, the focused one first"""
        for _ in range(10):  # on a busy machine swaymsg gives up sooner than sway answers, and then says nothing on stdout
            r = subprocess.run(['swaymsg', '-t', 'get_tree'], env=self.env, capture_output=True, text=True)
            if r.stdout.strip():
                break
            print('  swaymsg once more:', r.returncode, r.stderr.strip())
        else:
            raise Failed('sway does not answer: ' + r.stderr.strip())
        found = []

        def walk(n):
            if n.get('app_id') == 'ge.fosta.Mail':
                found.append((not n['focused'], n['name']))
            for k in n.get('nodes', []) + n.get('floating_nodes', []):
                walk(k)
        walk(json.loads(r.stdout))
        return [t for _, t in sorted(found)]

    def close_window(self):
        subprocess.run(['swaymsg', '[app_id=ge.fosta.Mail]', 'kill'], env=self.env, capture_output=True)

    def shot(self, name):
        path = name if os.path.isabs(name) else self.path(name)
        subprocess.run(['grim', path], env=self.env, check=True)
        return path

    def pixel(self, x, y):
        return tuple(subprocess.run(['grim', '-t', 'ppm', '-g', '%d,%d 1x1' % (x, y), '-'], env=self.env, check=True, capture_output=True).stdout[-3:])

    # ── What is on the screen, as (role, name, value, states, path) ──
    def at(self, name, path, member, args=None, iface='Accessible'):
        return self.call(self.access, name, path, A11Y + iface, member, args)

    def nodes(self, window=None):
        out = []
        try:
            root = '/org/a11y/atspi/accessible/root'
            for name, path in self.at('org.a11y.atspi.Registry', root, 'GetChildren')[0]:
                self.owner = name

                def walk(p, depth):
                    try:
                        props = self.call(self.access, name, p, 'org.freedesktop.DBus.Properties', 'GetAll', GLib.Variant('(s)', (A11Y + 'Accessible',)))[0]
                        role = self.at(name, p, 'GetRoleName')[0]
                        low, high = self.at(name, p, 'GetState')[0]
                        if depth == 1 and window and window not in props['Name']:
                            return
                        text = self.at(name, p, 'GetText', GLib.Variant('(ii)', (0, -1)), 'Text')[0] if role in ('entry', 'paragraph', 'label') else props['Description']
                        out.append((role, props['Name'], text, low | high << 32, p))
                        if props['ChildCount']:
                            for _, k in self.at(name, p, 'GetChildren')[0]:
                                walk(k, depth + 1)
                    except GLib.Error:
                        pass  # gone since
                walk(path, 0)
        except GLib.Error:
            pass
        return out

    def find(self, name, role=None):
        all = [n for n in self.nodes() if not role or n[0] == role]
        return next((n for n in all if n[1] == name), None) or next((n for n in all if n[1].startswith(name)), None)

    def see(self, name, role=None, seconds=8):
        return until(lambda: self.find(name, role), seconds, 'to see "%s"%s in %s' % (name, ' ' + role if role else '', [n[:2] for n in self.nodes()][:60]))

    def gone(self, name, role=None, seconds=8):
        until(lambda: not self.find(name, role), seconds, '"%s" to go' % name)

    def press(self, name, role=None):
        roles = (role,) if role else ('button', 'toggle button', 'switch', 'check box', 'radio button', 'page tab', 'tree item', 'list item', 'menu item', 'link', 'combo box')
        n = until(lambda: next((n for r in roles for n in [self.find(name, r)] if n), None), 8, 'to press "%s"' % name)
        end = time.time() + 8  # it may be grey for a moment, as Print while the pages are being laid out: a person waits as well
        while not self.at(self.owner, n[4], 'DoAction', GLib.Variant('(i)', (0,)), 'Action')[0]:
            if time.time() > end:
                raise Failed('"%s" cannot be pressed' % name)
            time.sleep(0.05)
        time.sleep(0.15)

    def stop(self, p, seconds=5):
        p.terminate()
        try:
            return p.wait(seconds)
        except subprocess.TimeoutExpired:
            p.kill()
            return 'killed'

    def end(self, keep=False):
        def tell(p, sig):
            try:
                os.killpg(p.pid, sig)  # each has a group of its own: a wrapper's child must not stay behind
            except ProcessLookupError:
                pass
        for p in self.running:
            if isinstance(p, Ours) and p.poll() and not p.asked:  # by itself, and not well: say so, whether the test asks or not
                print('  fosta %d ended by itself: %s' % (p.pid, 'exit status %d' % p.returncode if p.returncode > 0 else signal.Signals(-p.returncode).name))
                print('    ' + open(self.path('fosta.log'), errors='replace').read()[-1500:].replace('\n', '\n    '))
        for p in reversed(self.running):
            tell(p, signal.SIGTERM)
        for p in reversed(self.running):
            try:
                p.wait(3)
            except subprocess.TimeoutExpired:
                pass
            tell(p, signal.SIGKILL)
            p.wait()
        if keep:
            print('kept', self.dir)
        else:
            shutil.rmtree(self.dir, ignore_errors=True)
