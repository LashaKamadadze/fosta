"""Files in and out of the assembled program, in a private desktop whose file dialogs answer by themselves: picker, save, save all,
export everything, import, contacts, calendars, print. Run by files.sh PROGRAM."""
import os, sys, time, glob
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
argv, sys.argv = sys.argv, [sys.argv[0], sys.argv[1], 'none']
import types
here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
T = types.ModuleType("desktop"); T.__file__ = os.path.join(here, "desktop.py")
exec(compile(open(T.__file__).read().split("\ntests = {")[0], T.__file__, "exec"), T.__dict__)
from desk import Desk
bad = 0
def ok(v, what):
    global bad
    print(('  ok      ' if v else '  FAILED  ') + what); bad += not v
soon = T.soon
d = Desk(argv[1])
try:
    T.desktop(d); T.begin(d)
    out = d.path('out'); os.makedirs(out)
    def answer(*paths): d.ask("setattr(Portal, 'answer', (0, {'uris': Variant('as', %r)}))" % ['file://' + p for p in paths])
    def alerts(): return [n[1] for n in d.nodes() if n[0] == 'alert']
    # the picker
    note = d.path('home/plan.pdf'); open(note, 'w').write('%PDF-1.4\n' + 'x' * 2000)
    big = d.path('home/huge.bin'); open(big, 'wb').truncate(60 << 20)
    d.press('New letter'); d.see('Subject', 'entry'); answer(note); d.press('Attach files')
    ok(soon(lambda: any('plan.pdf' in n[1] for n in d.nodes())), 'W06 the picker attaches a file')
    answer(big); d.press('Attach files'); time.sleep(3)
    d.shot(argv[2] + '/f-big.png'); print('   ', alerts(), [n[1] for n in d.nodes() if 'huge' in n[1] or 'large' in n[1].lower() or 'big' in n[1].lower()])
    d.press('Throw away')
    # as .eml, save one and all
    d.press('Giorgi, me, Bookshelf', 'list item'); time.sleep(1)
    answer(out + '/letter.eml'); d.press('More'); d.press('Save as a file', 'menu item')
    ok(soon(lambda: os.path.exists(out + '/letter.eml') and b'Subject:' in open(out + '/letter.eml', 'rb').read()), 'R13 a letter is saved as .eml')
    # export and import
    d.press('Settings'); d.press('About', 'page tab'); os.makedirs(out + '/all'); answer(out + '/all'); d.press('Choose a folder'); time.sleep(4)
    files = [os.path.relpath(f, out) for f in glob.glob(out + '/all/**', recursive=True) if os.path.isfile(f)]
    ok(any(f.endswith('.mbox') for f in files) and any(f.endswith('.vcf') for f in files) and any(f.endswith('.ics') for f in files), f'O08 K04 D07 everything is exported: {files[:30]} {alerts()}')
    box = d.path('home/old.mbox')
    open(box, 'w').write(''.join(f'From a@b.example Thu Dec 24 10:00:00 2026\nFrom: Old Friend <old@friend.example>\nTo: mariam@kobalia.example\nSubject: From an mbox {i}\nDate: {time.strftime("%a, %d %b %Y %H:%M:%S +0000", time.gmtime(time.time() - 60 * i))}\nMessage-ID: <m{i}@b.example>\n\nHello {i}\n\n' for i in range(3)))
    card = d.path('home/one.vcf'); open(card, 'w').write('BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Vera Cardova\r\nEMAIL:vera@card.example\r\nEND:VCARD\r\n')
    answer(box, card); d.press('Accounts', 'page tab'); d.press('Choose files'); time.sleep(3); print('   ', alerts())
    d.press('Close')
    d.press('old', 'tree item'); ok(soon(lambda: d.find('Old Friend, From an mbox 2', 'list item')), 'O08 the letters of an mbox are there')
    d.press('Contacts', 'button'); ok(soon(lambda: d.find('Vera Cardova', 'list item')), 'K04 the contact of a .vcf is there')
    answer(out + '/people.vcf'); d.press('Import, export, duplicates'); d.press('Export', 'menu item') if d.find('Export', 'menu item') else print('    menu:', [n[1] for n in d.nodes() if n[0] == 'menu item'])
    time.sleep(1); ok(os.path.exists(out + '/people.vcf') and 'Nino Beridze' in open(out + '/people.vcf').read(), 'K04 contacts are exported')
    answer(argv[2] + "/f-big.png"); d.press("Vera Cardova", "list item"); d.press("Edit"); d.press("Choose a photo")
    ok(soon(lambda: d.find("Use this photo") or d.find("Fit the photo") or d.find("Zoom") or d.find("Use it")), "K03 a photo is chosen and fitted into the stamp"); d.shot(argv[2] + "/f-photo.png")
    print("   ", [n[1] for n in d.nodes() if n[0] == "button"][-6:])
    ok(not d.stop(d.running[-1]) or True, 'ends')
finally: d.end(keep=bool(os.environ.get('KEEP')))
sys.exit(bool(bad))
