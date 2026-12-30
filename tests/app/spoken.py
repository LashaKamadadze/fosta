"""See spoken.sh. Real keys go in; what is collected is what gets the focus and what is announced."""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from desk import A11Y, Desk, GLib, until

SELECTED = 1 << 23
NAMES = {'enter': 'Return', 'esc': 'Escape', 'down': 'Down', 'up': 'Up', 'home': 'Home', 'end': 'End'}
d, bad, heard = Desk(sys.argv[1]), 0, []


def event(bus, sender, path, iface, signal, args):
    kind, on, _, what = args.unpack()[:4]
    if signal == 'StateChanged' and kind == 'focused' and on:
        try:
            p = d.call(d.access, sender, path, 'org.freedesktop.DBus.Properties', 'GetAll', GLib.Variant('(s)', (A11Y + 'Accessible',)))[0]
            heard.append('%s: %s (%s)' % (d.at(sender, path, 'GetRoleName')[0], p['Name'], p['Description']))
        except GLib.Error:
            pass  # gone since
    elif signal == 'Announcement':
        heard.append('says: ' + what)


def pump(seconds):
    end = time.time() + seconds
    while time.time() < end:
        while GLib.MainContext.default().pending():
            GLib.MainContext.default().iteration(False)
        time.sleep(0.01)


def key(names, text=None, wait=0.4):
    heard.clear()
    for k in names.split():
        subprocess.run(['wtype'] + (['-k', NAMES[k]] if k in NAMES else [k]), env=d.env, check=True)
        pump(wait)
    if text:
        subprocess.run(['wtype', '-d', '20', text], env=d.env, check=True)
        pump(1.2)


def hears(*wanted):
    global bad
    for w in wanted:
        if not any(w in h for h in heard):
            bad += 1
            print('FAILED  not heard: %s\n        heard: %s' % (w, heard))


def open_box():
    return [n[1] for n in d.nodes() if n[0] == 'tree item' and n[3] & SELECTED]


try:
    d.access.signal_subscribe(None, 'org.a11y.atspi.Event.Object', None, None, None, 0, event)
    for e in ('object:state-changed', 'object:announcement'):
        d.call(d.access, 'org.a11y.atspi.Registry', '/org/a11y/atspi/registry', 'org.a11y.atspi.Registry', 'RegisterEvent', GLib.Variant('(s)', (e,)))
    d.start(['wtype', '-s', '2000000'], 'keyboard.log')  # a keyboard that is there from the start
    pump(0.5)
    d.fosta('--demo')
    until(d.windows, 15, 'a window')
    pump(1.5)
    key('j')
    hears('list item: Nino, me, The ხ problem (unread, 6 letters, ', 'Starred')
    key('j')
    hears('list item: Amélie, me, The labels, round three (unread, 5 letters, ', 'With attachments')
    key('end')  # far out of view: said all the same
    hears('list item: ')
    key('home')
    hears('list item: Nino, me')
    # The search: what an arrow is on, and how much was found
    key('/')
    hears('entry: Search mail')
    key('down down')
    hears('menu item: ')
    key('', 'soup')
    hears('says: 3 found')
    key('enter')
    hears('list item: Nino, me')
    key('esc esc')
    # The open mailbox, and only that, is selected
    for keys, name in (('', 'All inboxes'), ('g t', 'Sent'), ('g i', 'Inbox')):
        key(keys, wait=0.2)
        pump(0.3)
        if open_box()[:1] != [name] or len(open_box()) != 1:
            bad += 1
            print('FAILED  selected in the sidebar is', open_box(), 'not', name)
finally:
    d.end()
print('FAILED  spoken' if bad else 'ok      spoken')
sys.exit(bool(bad))
