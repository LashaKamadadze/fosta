"""Reads the app of tests/test_a11y.c the way a screen reader does, through
libatspi. Commands come on stdin, one expression a line; answers go to stdout."""
import sys

import gi
gi.require_version('Atspi', '2.0')
from gi.repository import Atspi, GLib

Atspi.init()
events = []


def seen(e):
    if e.type.endswith(':defunct'):  # made by libatspi itself when it forgets an object
        return
    v = e.any_data
    events.append((e.type, e.source.get_name() if e.source else None, e.detail1, e.detail2, v if isinstance(v, (str, int)) else None))


listener = Atspi.EventListener.new(seen)
for t in ('object:state-changed', 'object:children-changed', 'object:property-change', 'object:text-changed', 'object:text-caret-moved',
          'object:text-selection-changed', 'object:announcement', 'window'):
    listener.register(t)


def app():
    d = Atspi.get_desktop(0)
    for i in range(d.get_child_count()):
        a = d.get_child_at_index(i)
        if a and a.get_name() == 'Fosta':
            return a


def tree(o=None):
    o = o or app()
    return [o.get_role_name(), o.get_name(), [tree(o.get_child_at_index(i)) for i in range(o.get_child_count())]]


def find(name, o=None):
    o = o or app()
    if o.get_name() == name:
        return o
    for i in range(o.get_child_count()):
        f = find(name, o.get_child_at_index(i))
        if f:
            return f


def states(name):
    return sorted(Atspi.state_get_name(s) if hasattr(Atspi, 'state_get_name') else s.value_nick for s in find(name).get_state_set().get_states())


def box(name, kind=Atspi.CoordType.WINDOW):
    e = find(name).get_extents(kind)
    return e.x, e.y, e.width, e.height


def turn(seconds=0.2):
    loop = GLib.MainLoop()
    GLib.timeout_add(int(seconds * 1000), loop.quit)
    loop.run()


def happened():
    turn()
    out = list(events)
    events.clear()
    return out


print('ready', flush=True)
for line in sys.stdin:
    try:
        r = str(eval(line))
    except Exception as e:
        r = repr(e)
    print(r.replace('\n', '\\n'), flush=True)
