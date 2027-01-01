"""See spoken.sh. Real keys go in; what is collected is what gets the focus and what is announced."""
import datetime
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from desk import A11Y, Desk, GLib, until

SELECTABLE, SELECTED = 1 << 22, 1 << 23
NAMES = {'enter': 'Return', 'esc': 'Escape', 'down': 'Down', 'up': 'Up', 'home': 'Home', 'end': 'End', 'right': 'Right', 'left': 'Left'}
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


def chord(mod, k, wait=0.6):
    heard.clear()
    subprocess.run(['wtype', '-M', mod, '-k', k, '-m', mod], env=d.env, check=True)
    pump(wait)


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
    # "Not selected" would be said with every row that could be, while nobody chooses anything; with one chosen it is worth saying
    rows = lambda: [bool(n[3] & SELECTABLE) for n in d.nodes() if n[0] == 'list item']
    if any(rows()):
        bad += 1
        print('FAILED  rows are selectable though nothing is chosen')
    key('x')
    if not all(rows()):
        bad += 1
        print('FAILED  one is chosen, and the others do not say that they are not')
    key('esc')
    # The day beside the mail: that it is there, and in a narrow window it has the keys at once
    subprocess.run(['wtype', '-M', 'ctrl', '-M', 'shift', '-k', 'backslash', '-m', 'shift', '-m', 'ctrl'], env=d.env, check=True)
    pump(1)
    hears('says: Day beside the mail: On')
    # The planner and the contacts: their arrows work without the focus, and say where they are
    chord('ctrl', '2')
    key('c')
    # A day on which the demo has nothing else before it: what is there every three days from today on falls on one of two days that follow each other at most
    at = next(x for x in (datetime.date(2031, 3, 12), datetime.date(2031, 3, 11)) if (x - datetime.date.today()).days % 3)
    day, after = (f'{x:%A} {x.day} March 2031' for x in (at, at + datetime.timedelta(days=1)))
    key('', f'Dentist {at.day} march 2031 10:00 for 1 hour')
    hears(f'says: {day}, 10:00 to 11:00')
    key('enter', wait=1)
    hears('says: Added Dentist to the calendar', f'list item: Dentist ({day}, 10:00 to 11:00)')
    key('d')
    hears('says: Day')
    key('right')
    hears(f'button: {after}')
    key('left')
    hears(f'button: {day}')
    key('down')
    hears(f'list item: Dentist ({day}, 10:00 to 11:00)')
    key('enter', wait=1)
    hears(f'says: Dentist. {day}, 10:00 to 11:00. 1 h, in ', '. Reminder 10 min before. Mariam')  # the card of the event, whole
    key('esc')
    chord('ctrl', '3')
    key('down')
    hears('list item: Nino Beridze (nino.beridze@post.example)')
    chord('ctrl', '1')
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
