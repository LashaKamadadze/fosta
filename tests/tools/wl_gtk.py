"""A GTK 4 window that others can drag to and from, for wl_desktop.py. Lines on standard input:

give text|html|files|image   what a drag from it carries        copy text|html|files|image   to the clipboard
want text|html|files|image   what a drop on it is read as       paste text|html|files|image|formats
"""
import os, sys, threading
import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, Gio, GLib, GObject, Gtk

TITLE = sys.argv[1] if len(sys.argv) > 1 else "Toolkit"
FILES = sys.argv[2:]
state = {"give": "text", "want": "text"}
KINDS = {"text": GObject.TYPE_STRING, "files": Gdk.FileList, "image": Gdk.Texture}


def say(*a):
    print(*a, flush=True)


def picture():
    w, h = 40, 30
    data = bytes([200, 56, 90, 255]) * (w * h)
    return Gdk.MemoryTexture.new(w, h, Gdk.MemoryFormat.R8G8B8A8, GLib.Bytes.new(data), w * 4)


def content(kind):
    if kind == "html":
        return Gdk.ContentProvider.new_for_bytes("text/html", GLib.Bytes.new("<i>from gtk ფ</i>".encode()))
    v = GObject.Value()
    v.init(KINDS[kind])
    if kind == "text":
        v.set_string("from gtk ფოსტა")
    elif kind == "files":
        v.set_boxed(Gdk.FileList.new_from_list([Gio.File.new_for_path(f) for f in FILES]))
    else:
        v.set_object(picture())
    return Gdk.ContentProvider.new_for_value(v)


def describe(kind, value):
    if kind == "text":
        return repr(value)
    if kind == "files":
        out = []
        for f in value.get_files():
            try:
                ok, data, _ = f.load_contents(None)
            except GLib.Error as e:
                data = str(e).encode()
            out.append(f"{f.get_path()} {len(data)} {data[:60]!r}")
        return " | ".join(out)
    d = Gdk.TextureDownloader.new(value)
    d.set_format(Gdk.MemoryFormat.R8G8B8A8)
    data, stride = d.download_bytes()
    return f"{value.get_width()}x{value.get_height()} first {list(data.get_data()[:4])}"


def read_html(stream, done):
    got = []

    def more(s, res):
        b = s.read_bytes_finish(res)
        if b.get_size():
            got.append(b.get_data())
            s.read_bytes_async(65536, 0, None, more)
        else:
            done(b"".join(got).decode())
    stream.read_bytes_async(65536, 0, None, more)


class Win(Gtk.ApplicationWindow):
    def __init__(self, app):
        super().__init__(application=app, title=TITLE, default_width=500, default_height=300)
        area = Gtk.Label(label=TITLE)
        self.set_child(area)
        src = Gtk.DragSource(actions=Gdk.DragAction.COPY)
        src.connect("prepare", lambda s, x, y: content(state["give"]))
        src.connect("drag-begin", lambda s, d: say("drag begin"))
        src.connect("drag-end", lambda s, d, m: say("drag end"))
        src.connect("drag-cancel", lambda s, d, r: say("drag cancel", r.value_nick) or False)
        area.add_controller(src)
        t = Gtk.DropTargetAsync(actions=Gdk.DragAction.COPY | Gdk.DragAction.MOVE)
        t.connect("drag-enter", self.enter)
        t.connect("drag-leave", lambda t, d: say("drop leave"))
        t.connect("drop", self.drop)
        area.add_controller(t)
        self.connect("notify::is-active", lambda *a: say("active", self.is_active()))

    def enter(self, target, drop, x, y):
        say("enter", " ".join(drop.get_formats().get_mime_types() or []))
        return Gdk.DragAction.COPY

    def drop(self, target, drop, x, y):
        kind = state["want"]

        def end():
            drop.finish(Gdk.DragAction.COPY)
        if kind == "html":
            def opened(d, res):
                stream, mime = d.read_finish(res)
                read_html(stream, lambda s: (say("dropped html", mime, repr(s)), end()))
            drop.read_async(["text/html"], 0, None, opened)
        else:
            def ready(d, res):
                try:
                    say("dropped", kind, describe(kind, d.read_value_finish(res)))
                except GLib.Error as e:
                    say("drop failed", e.message)
                end()
            drop.read_value_async(KINDS[kind], 0, None, ready)
        return True

    def command(self, line):
        word, _, arg = line.partition(" ")
        clip = self.get_clipboard()
        if word in state:
            state[word] = arg
            say("ok", line)
        elif word == "copy":
            self.kept = content(arg)
            say("copied", arg, clip.set_content(self.kept))
        elif word == "paste" and arg == "formats":
            say("formats", " ".join(clip.get_formats().get_mime_types() or []))
        elif word == "paste" and arg == "html":
            def opened(c, res):
                stream, mime = c.read_finish(res)
                read_html(stream, lambda s: say("pasted html", mime, repr(s)))
            clip.read_async(["text/html"], 0, None, opened)
        elif word == "paste":
            def ready(c, res):
                try:
                    say("pasted", arg, describe(arg, c.read_value_finish(res)))
                except GLib.Error as e:
                    say("paste failed", e.message)
            clip.read_value_async(KINDS[arg], 0, None, ready)
        elif word == "quit":
            self.close()


def activate(app):
    win = Win(app)
    win.present()

    def reader():
        for line in sys.stdin:
            GLib.idle_add(win.command, line.strip())
        GLib.idle_add(win.close)
    threading.Thread(target=reader, daemon=True).start()
    GLib.timeout_add(300, lambda: say("ready") or False)


app = Gtk.Application(flags=Gio.ApplicationFlags.NON_UNIQUE)
app.connect("activate", activate)
app.run([])
say("bye")
