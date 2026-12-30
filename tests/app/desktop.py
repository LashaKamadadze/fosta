"""The program among other programs: tray, notifications, a second start, files
and addresses, light and dark, starting at login. Run by desktop.sh.
What waits for somebody else's change is printed as OPEN and only fails with
STRICT=1."""
import os
import sys
import time
import traceback
import urllib.parse

from desk import Desk, Failed, GLib, until

program = sys.argv[1]
only = sys.argv[2:]
strict = bool(os.environ.get('STRICT'))
bad = open_points = 0

EML = '''From: Lia Example <lia@far.example>
To: mariam@kobalia.example
Subject: %s
Date: %s
Message-ID: <%s@far.example>
MIME-Version: 1.0
Content-Type: text/plain; charset=utf-8

This came from a file.
'''
ICS = 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//t//t//EN\r\nBEGIN:VEVENT\r\nUID:desk1@x\r\nDTSTAMP:20200101T000000Z\r\nDTSTART:%s\r\nDURATION:PT1H\r\nSUMMARY:Imported meeting\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n'


def holds(ok, what):
    global bad
    if not ok:
        bad += 1
        print('  FAILED:', what)


def waits(ok, what):
    global open_points
    if not ok:
        open_points += 1
        print('  OPEN:', what)


def soon(fn, seconds=8):
    try:
        return until(fn, seconds)
    except Failed:
        return None


def tip(d):
    return d.ask('item.sni.get_tool_tip()').split("'")[3]


def unread(d):
    word = tip(d).split()[0]
    return int(word) if word.isdigit() else 0


def desktop(d):
    for s in ('watcher', 'notes', 'portal'):
        d.ask('start_%s()' % s)


def begin(d, *args, hour=15):
    """The demo mailbox in a program that was started as usual, and for it it is this hour now"""
    p = d.fosta(*args, TZ='XXX%d' % ((time.gmtime().tm_hour - hour + 36) % 24 - 12))
    d.press('Look around first')
    d.see('All inboxes')
    until(lambda: d.ask('len(watcher.items)') != '0', 5, 'the tray')
    d.ask('item.open(watcher.items[-1])')
    return p


def menu(d, id):
    d.ask("item.menu.call_event(%d, 'clicked', Variant('i', 0), 0)" % id)


def test_tray(d):
    desktop(d)
    p = begin(d)
    holds('Fosta' in d.windows()[0], 'a window with a title')
    n = unread(d)
    holds(n > 0 and d.find('All inboxes', 'tree item')[2] == str(n), 'the tray counts as the sidebar does')
    layout = d.ask('item.layout()')
    holds(all("'%s'" % w in layout for w in ('Open Fosta', 'New letter', 'Check for mail', 'Quit', 'Inbox (%d)' % n)), 'the menu: ' + layout)
    d.close_window()
    holds(soon(lambda: not d.windows()) and p.poll() is None and d.has('ge.fosta.Mail'), 'closing the window keeps it running')
    d.ask('item.sni.call_provide_xdg_activation_token("t")')
    d.ask('item.sni.call_activate(0, 0)')
    holds(soon(d.windows), 'a click on the icon brings it back')
    d.close_window()
    soon(lambda: not d.windows())
    menu(d, 3)
    holds(soon(d.windows) and soon(lambda: d.find('Inbox', 'heading') or d.find('All inboxes', 'heading')), 'Inbox in the menu')
    menu(d, 2)
    holds(soon(lambda: d.find('Subject', 'entry')), 'New message in the menu')
    d.press('Close and keep the draft')
    d.press('Calendar', 'button')
    menu(d, 2)
    waits(soon(lambda: d.find('Subject', 'entry'), 2), 'New message in the tray, while the calendar shows')
    waits(int(d.ask('item.yellow()')) > 15, 'the stamp in the tray is printed in yellow when there is unread mail')
    menu(d, 5)
    holds(soon(lambda: p.poll() is not None, 5) and p.returncode == 0, 'Quit in the menu')
    holds(d.ask("raw('org.freedesktop.DBus', '/', 'org.freedesktop.DBus', 'NameHasOwner', 's', [watcher.items[-1]])") == '[False]', 'the icon is gone')


def test_tray_boxes(d):
    """Closed to the tray: the processes in which the open letter was read end, those that wait ready stay"""
    from boxes_end import boxes
    desktop(d)
    p = begin(d)
    d.press('Giorgi, me, Bookshelf', 'list item')
    d.see('Bookshelf', 'heading')
    time.sleep(1.5)
    before = boxes(p.pid)
    d.close_window()
    until(lambda: not d.windows(), 5, 'the window to close')
    holds(soon(lambda: before - boxes(p.pid)), 'the box of the letter has ended')
    d.ask('item.sni.call_activate(0, 0)')
    holds(soon(d.windows), 'and the window comes back')


def test_no_tray(d):
    d.ask('start_notes()')
    p = d.fosta()
    d.press('Look around first')
    d.see('All inboxes')
    d.close_window()
    waits(soon(lambda: p.poll() is not None, 3), 'closing the window ends the program where nothing shows the tray icon')


def letter_from_nino(d):
    """Writes to Nino, who answers; gives the notification's id"""
    n = int(d.ask('len(notes.got)'))
    holds(d.fosta('mailto:nino.beridze@post.example?subject=Tea').wait(5) == 0, 'a second start ends at once')
    d.press('Send')
    d.see('Sent to Nino')
    d.close_window()
    until(lambda: int(d.ask('len(notes.got)')) > n, 30, 'a notification')
    return d.ask("notes.got[-1]['id']")


def test_notifications(d):
    desktop(d)
    begin(d)
    n = unread(d)
    id = letter_from_nino(d)  # the window is closed from here on
    holds(d.ask("(notes.got[-1]['title'], notes.got[-1]['body'].split(chr(10))[0])") == "('Nino Beridze', 'Re: Tea')", 'who and what')
    holds(d.ask("notes.got[-1]['actions'][::2]") == "['default', 'archive', 'read', 'inline-reply']", 'the actions')
    holds(d.ask("notes.got[-1]['hints']['desktop-entry']") == 'ge.fosta.Mail', 'the desktop entry')
    holds(unread(d) == n + 1, 'one more unread')
    # A click: the window comes with the letter open
    d.ask("(notes.ActivationToken(%s, 'tok'), notes.ActionInvoked(%s, 'default'))" % (id, id))
    holds(soon(d.windows) and soon(lambda: d.find('Tea', 'heading')) and soon(lambda: d.find('Nino Beridze', 'article')), 'a click opens the letter')
    holds(soon(lambda: unread(d) == n), 'and it counts as read')


def test_notification_night(d):
    """At night it offers quiet hours in the place of "Mark as read", as long as there are none"""
    desktop(d)
    begin(d, hour=23)
    n = unread(d)
    id = letter_from_nino(d)
    holds(d.ask("notes.got[-1]['actions']") == "['default', 'Open', 'archive', 'Archive', 'night', 'Not at night', 'inline-reply', 'Reply']", 'the actions')
    d.ask("notes.ActionInvoked(%s, 'night')" % id)
    holds(soon(lambda: any('quiet_from' in open(os.path.join(at, f)).read() for at, _, files in os.walk(d.path('')) for f in files if f == 'settings')), 'the hours are kept')
    holds(unread(d) == n + 1 and not d.windows(), 'the letter stays unread, and no window comes')


def test_notification_read(d):
    desktop(d)
    begin(d)
    n = unread(d)
    id = letter_from_nino(d)
    d.ask("notes.ActionInvoked(%s, 'read')" % id)
    holds(soon(lambda: unread(d) == n) and not d.windows(), 'mark as read, without a window')
    d.ask('item.sni.call_activate(0, 0)')
    holds((d.see('Nino, me, Tea', 'list item')[2] or '') != 'unread', 'it is read in the list')


def test_notification_archive(d):
    desktop(d)
    begin(d)
    n = unread(d)
    id = letter_from_nino(d)
    d.ask("notes.ActionInvoked(%s, 'archive')" % id)
    holds(soon(lambda: unread(d) == n) and not d.windows(), 'archive, without a window')
    d.ask('item.sni.call_activate(0, 0)')
    d.see('All inboxes', 'heading')
    holds(not d.find('Nino, me, Tea', 'list item'), 'it is out of the inbox')
    d.press('Archive', 'tree item')
    holds(soon(lambda: d.find('Nino, me, Tea', 'list item')), 'and in the archive')


def test_notification_reply(d):
    desktop(d)
    begin(d)
    id = letter_from_nino(d)
    d.ask("notes.NotificationReplied(%s, 'With <honey> & lemon')" % id)
    holds(not d.windows(), 'a reply in the notification needs no window')
    time.sleep(11)  # it can be taken back for ten seconds
    d.ask('item.sni.call_activate(0, 0)')
    d.press('Sent', 'tree item')
    d.press('To Nino Beridze, Tea', 'list item')
    holds(soon(lambda: d.find('Mariam Kobalia', 'article')), 'the reply is in the conversation')
    said = lambda: any('With <honey> & lemon' in n[1] + n[2] for n in d.nodes() if n[0] != 'list item')
    waits(soon(said, 3), 'the reply has the words typed into the notification')


def test_second_start(d):
    desktop(d)
    begin(d)
    p = d.fosta('mailto:nino.beridze@post.example?cc=ana@x.example&subject=Tea%20at%20five%3F&body=Shall%20we%3F%0D%0A%E1%83%90%20%26%20b')
    holds(p.wait(5) == 0, 'the second one ends')
    s = d.see('Subject', 'entry')
    holds(s[2] == 'Tea at five?' and d.find('Letter', 'entry')[2].startswith('Shall we?\nა & b'), 'subject and text: %r' % (s[2],))
    holds(d.find('Nino Beridze', 'button') and d.find('ana@x.example', 'button'), 'the recipients')
    holds(len(d.windows()) == 1, 'still one window')
    d.close_window()
    soon(lambda: not d.windows())
    d.fosta().wait(5)
    holds(soon(d.windows) and soon(lambda: (d.find('Subject', 'entry') or [0] * 3)[2] == 'Tea at five?'), 'started again: the window is back, and the letter in it')
    d.press('Throw away')
    d.fosta('--compose').wait(5)
    holds(soon(lambda: (d.find('Subject', 'entry') or [0] * 3)[2] == ''), '--compose')


def test_files(d):
    desktop(d)
    begin(d)
    now = time.time()
    files = {}
    for key, name in (('eml', 'plain.eml'), ('uri', 'ჩემი letter 100%.eml'), ('ics', 'a b.ics'), ('other', 'report.pdf')):
        files[key] = d.path('home/' + name)
    date = time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime(now - 60))
    open(files['eml'], 'w').write(EML % ('Imported by path', date, 'a'))
    open(files['uri'], 'w').write(EML % ('Imported by address', date, 'b'))
    open(files['ics'], 'w', newline='').write(ICS % time.strftime('%Y%m%dT043000', time.localtime(now + 40 * 86400)))  # nowhere near what the calendar shows by itself
    open(files['other'], 'w').write('%PDF-1.4\n')
    d.fosta(os.path.basename(files['eml'])).wait(5)  # relative to where the second one stands
    holds(soon(lambda: d.find('Lia Example, Imported by path', 'list item')), 'a letter from a file')
    waits(soon(lambda: d.find('Imported by path', 'heading'), 2), 'and it is open')
    d.fosta('file://' + urllib.parse.quote(files['uri'])).wait(5)
    holds(soon(lambda: d.find('Lia Example, Imported by address', 'list item')), 'a file:// address with spaces, Georgian and a percent sign')
    d.fosta(files['ics']).wait(5)
    holds(soon(lambda: d.find('Imported meeting')), 'an event from a file: the calendar goes to its day, early as it is')
    d.press('Mail', 'button')
    d.fosta(files['other']).wait(5)
    holds(soon(lambda: d.find('Subject', 'entry')) and soon(lambda: any('report.pdf' in n[1] for n in d.nodes())), 'any other file is attached to a new letter')
    d.fosta(d.path('home/none.eml')).wait(5)
    holds(soon(lambda: any(n[0] == 'alert' and 'no longer there' in n[1] for n in d.nodes())), 'a missing file is told')


def test_first_start_address(d):
    """The same address at the first start, as a file manager gives it"""
    desktop(d)
    name = d.path('home/my letter.ics')
    open(name, 'w', newline='').write(ICS % time.strftime('%Y%m%dT120000'))
    d.fosta('--demo', 'file://' + urllib.parse.quote(name))
    waits(soon(lambda: d.find('Imported meeting'), 4), 'a file:// address with a space at the first start')


def test_colours(d):
    desktop(d)
    begin(d)
    at = lambda: d.pixel(4, 400)
    holds(soon(lambda: at() == (0x17, 0x20, 0x2C)), 'dark, as the system says: %s' % (at(),))
    d.ask('settings.set(2)')
    holds(soon(lambda: at() == (0xE9, 0xED, 0xF1), 3), 'light at once: %s' % (at(),))
    d.ask('settings.set(1)')
    holds(soon(lambda: at() == (0x17, 0x20, 0x2C), 3), 'and dark again')


def test_login(d):
    desktop(d)
    p = begin(d)
    file = d.path('config/autostart/ge.fosta.Mail.desktop')
    line = lambda: next((l[5:].strip() for l in open(file) if l.startswith('Exec=')), '') if os.path.exists(file) else ''
    d.press('Settings')
    d.press('Start when you log in', 'switch')
    holds(soon(lambda: line() == 'fosta'), 'an autostart file: ' + line())
    d.press('Start without a window', 'switch')
    holds(soon(lambda: line() == 'fosta --hidden'), 'that starts it hidden: ' + line())
    holds(d.stop(p) == 0, 'it ends well when told to')
    d.ask('watcher.items.clear()')
    p = d.fosta(*line().split()[1:])
    holds(soon(lambda: d.ask('len(watcher.items)') == '1') and not d.windows() and p.poll() is None, 'started at login: an icon and no window')
    d.ask('item.open(watcher.items[-1])')
    d.ask('item.sni.call_activate(0, 0)')
    holds(soon(d.windows), 'a click opens the window')
    d.press('Look around first')
    d.press('Settings')
    d.press('Start when you log in', 'switch')
    holds(soon(lambda: not os.path.exists(file)), 'and off again')


def test_activation(d):
    """Started by the bus, as launchers do with DBusActivatable"""
    desktop(d)
    app = lambda member, sig, *args: d.call(d.session, 'ge.fosta.Mail', '/ge/fosta/Mail', 'org.freedesktop.Application', member, GLib.Variant(sig, args))
    app('Activate', '(a{sv})', {'activation-token': GLib.Variant('s', 'x')})
    holds(soon(d.windows), 'Activate starts it and shows the window')
    d.press('Look around first')
    d.see('All inboxes')
    app('Open', '(asa{sv})', ['mailto:ana@x.example?subject=By%20the%20bus'], {})
    holds(soon(lambda: (d.find('Subject', 'entry') or [0] * 3)[2] == 'By the bus'), 'Open with an address')
    d.press('Throw away')
    app('ActivateAction', '(sava{sv})', 'compose', [], {})
    holds(soon(lambda: d.find('Subject', 'entry')), 'the action "New letter"')
    d.press('Close and keep the draft')
    app('ActivateAction', '(sava{sv})', 'calendar', [], {})
    waits(soon(lambda: d.find('New event', 'button'), 2), 'the action "Calendar"')


def test_locked(d):
    """The program has locked itself (src/sys/self.c): it may start nothing and writes in its own folders alone. What a person asks for goes on"""
    for name, does in (('xdg-open', 'echo "$@" >>%s' % d.path('opened')), ('lp', 'for f; do :; done; cp "$f" %s' % d.path('printed.pdf'))):
        with open(d.path('bin/' + name), 'w') as f:
            f.write('#!/bin/sh\ngrep -E "^(NoNewPrivs|Seccomp):" /proc/self/status >%s\n%s\n' % (d.path(name + '.status'), does))
        os.chmod(d.path('bin/' + name), 0o755)
    said = lambda name: open(d.path(name)).read() if os.path.exists(d.path(name)) else ''
    free = lambda name: said(name + '.status').split() == ['NoNewPrivs:', '0', 'Seccomp:', '0']
    for s in ('watcher', 'notes'):
        d.ask('start_%s()' % s)
    p = begin(d)
    status = open('/proc/%d/status' % p.pid).read()
    holds('NoNewPrivs:\t1' in status and 'Seccomp:\t2' in status and 'no fence' not in said('fosta.log'), 'it has locked itself')
    # A link, without a portal: xdg-open, which is not locked in any way
    name = d.path('home/link.eml')
    open(name, 'w').write(EML.replace('This came from a file.', 'Look at https://far.example/tea?for=two') % ('A link', time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime(time.time() - 60)), 'l'))
    d.fosta(name).wait(5)
    d.press('Lia Example, A link', 'list item')
    d.press('https://far.example/tea?for=two', 'link')
    holds(soon(lambda: 'https://far.example/tea?for=two' in said('opened')) and free('xdg-open'), 'a link opens, in a program that has all its rights: %s, %s' % (said('opened'), said('xdg-open.status')))
    # On paper
    d.press('More')
    d.press('Print', 'menu item')
    d.press('Print', 'button')
    holds(soon(lambda: said('lp.status')) and soon(lambda: os.path.exists(d.path('printed.pdf')) and open(d.path('printed.pdf'), 'rb').read(5) == b'%PDF-') and free('lp'), 'a letter is printed: ' + said('lp.status'))
    # To places that a person chose, outside of our own folders: without a portal, and through it
    d.press('More')
    d.press('Save as a file', 'menu item')
    holds(soon(lambda: 'Look at' in said('home/Downloads/A link.eml')), 'a letter is saved among the downloads')
    d.ask('start_portal()')
    d.ask("setattr(Portal, 'answer', (0, {'uris': Variant('as', ['file://%s'])}))" % d.path('home/kept.eml'))
    d.press('More')
    d.press('Save as a file', 'menu item')
    holds(soon(lambda: 'Look at' in said('home/kept.eml')), 'a letter is saved where the person said: ' + str(os.listdir(d.path('home'))))
    d.press('Settings')
    os.mkdir(d.path('home/all'))
    d.ask("setattr(Portal, 'answer', (0, {'uris': Variant('as', ['file://%s'])}))" % d.path('home/all'))
    d.press('About', 'page tab')
    d.press('Choose a folder', 'button')
    holds(soon(lambda: {'mbox', 'vcf', 'ics'} <= {n.rsplit('.')[-1] for n in os.listdir(d.path('home/all'))}), 'everything is exported: ' + str(os.listdir(d.path('home/all'))))
    sizes = lambda: [os.path.getsize(d.path('home/all/' + n)) for n in os.listdir(d.path('home/all'))]
    def still():
        was = sizes()
        time.sleep(1.5)
        return all(was) and was == sizes()
    holds(soon(still, 40), 'to the last letter')
    holds(d.stop(p) == 0, 'it ends well')
    handed = d.path('run/fosta-open')
    holds(not os.path.isdir(handed) or not os.listdir(handed), 'and leaves nothing that it handed out')


def test_first_letter(d):
    """A mailto: link on a fresh installation"""
    desktop(d)
    d.fosta('mailto:nino.beridze@post.example?subject=First')
    d.press('Look around first')
    d.see('All inboxes')
    holds((d.see('Subject', 'entry'))[2] == 'First', 'the letter is there once there is an account')
    waits(soon(lambda: d.find('From', 'button'), 2), 'and has a sender')


tests = {k[5:]: v for k, v in list(globals().items()) if k.startswith('test_')}
for name, test in tests.items():
    if only and name not in only:
        continue
    t, before = time.time(), bad
    d = Desk(program, activation=name == 'activation')
    try:
        test(d)
    except (Failed, GLib.Error, OSError) as e:
        holds(False, ''.join(traceback.format_exception(e)[-2:]).strip())
    if bad > before:
        print('  ' + open(d.path('fosta.log')).read()[-800:].replace('\n', '\n  ') if os.path.exists(d.path('fosta.log')) else '')
    crashed = [p.args[0] for p in d.running if p.poll() is not None and p.returncode in (-11, -6, -8, -4, -7)]
    holds(not [c for c in crashed if c == d.program], 'no crash')
    d.end(keep=bool(os.environ.get('KEEP')))
    print('%-7s %s (%.0f s)' % ('ok' if bad == before else 'FAILED', name, time.time() - t), flush=True)
print('%d failed, %d open' % (bad, open_points))
sys.exit(bool(bad or (strict and open_points)))
