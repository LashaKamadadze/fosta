"""an event that begins in a minute is announced by the desktop. Run by remind.sh PROGRAM."""
import os, sys, time, types
here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, here)
argv, sys.argv = sys.argv, [sys.argv[0], sys.argv[1], 'none']
T = types.ModuleType("desktop"); T.__file__ = os.path.join(here, "desktop.py")
exec(compile(open(T.__file__).read().split("\ntests = {")[0], T.__file__, "exec"), T.__dict__)
d = T.Desk(argv[1])
try:
    T.desktop(d); T.begin(d)
    f = d.path('home/soon.ics'); at = time.time() + 75
    stamp = time.strftime('%Y%m%dT%H%M%SZ', time.gmtime(at))
    open(f, 'w', newline='').write('BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//t//t//EN\r\nBEGIN:VEVENT\r\nUID:soon1@x\r\nDTSTAMP:20200101T000000Z\r\nDTSTART:%s\r\nDURATION:PT1H\r\nSUMMARY:Kettle inspection\r\n'
        'BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:x\r\nTRIGGER:-PT1M\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' % stamp)
    d.fosta(f).wait(5)
    print('the event is there:', bool(T.soon(lambda: d.find('Kettle inspection'))))
    d.shot(argv[2] + '/remind.png'); said = T.soon(lambda: (lambda g: 'Kettle inspection' in g and g)(d.ask('repr(notes.got)')), 100)
    print('announced:', said and said[-400:])
    sys.exit(not said)
finally: d.end()
