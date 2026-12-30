"""The same as wl_gtk.py, with Qt 6."""
import sys, threading
from PyQt6.QtCore import QMimeData, QObject, Qt, QTimer, QUrl, pyqtSignal
from PyQt6.QtGui import QColor, QDrag, QGuiApplication, QImage
from PyQt6.QtWidgets import QApplication, QWidget

TITLE = sys.argv[1] if len(sys.argv) > 1 else "Toolkit"
FILES = sys.argv[2:]
state = {"give": "text", "want": "text"}


def say(*a):
    print(*a, flush=True)


def content(kind):
    m = QMimeData()
    if kind == "text":
        m.setText("from qt ფოსტა")
    elif kind == "html":
        m.setHtml("<i>from qt ფ</i>")
    elif kind == "files":
        m.setUrls([QUrl.fromLocalFile(f) for f in FILES])
    else:
        im = QImage(40, 30, QImage.Format.Format_ARGB32)
        im.fill(QColor(200, 56, 90))
        m.setImageData(im)
    return m


def describe(kind, m):
    if kind == "text":
        return repr(m.text())
    if kind == "html":
        return repr(m.html())
    if kind == "files":
        out = []
        for u in m.urls():
            data = open(u.toLocalFile(), "rb").read()
            out.append(f"{u.toLocalFile()} {len(data)} {data[:60]!r}")
        return " | ".join(out)
    im = m.imageData()
    if im is None:
        return "no image"
    c = im.pixelColor(0, 0)
    return f"{im.width()}x{im.height()} first {[c.red(), c.green(), c.blue(), c.alpha()]}"


class Win(QWidget):
    def __init__(self):
        super().__init__()
        self.setWindowTitle(TITLE)
        self.resize(500, 300)
        self.setAcceptDrops(True)

    def changeEvent(self, e):
        if e.type() == e.Type.ActivationChange:
            say("active", self.isActiveWindow())

    def mousePressEvent(self, e):
        self.at = e.position()

    def mouseMoveEvent(self, e):
        if not e.buttons() & Qt.MouseButton.LeftButton or (e.position() - self.at).manhattanLength() < 8:
            return
        d = QDrag(self)
        d.setMimeData(content(state["give"]))
        say("drag begin")
        say("drag end", d.exec(Qt.DropAction.CopyAction))

    def dragEnterEvent(self, e):
        say("enter", " ".join(e.mimeData().formats()))
        e.acceptProposedAction()

    def dragLeaveEvent(self, e):
        say("drop leave")

    def dropEvent(self, e):
        say("dropped", state["want"], describe(state["want"], e.mimeData()))
        e.acceptProposedAction()


class Lines(QObject):
    came = pyqtSignal(str)


app = QApplication(sys.argv[:1])
win = Win()


def command(line):
    word, _, arg = line.partition(" ")
    clip = QGuiApplication.clipboard()
    if word in state:
        state[word] = arg
        say("ok", line)
    elif word == "copy":
        clip.setMimeData(content(arg))
        say("copied", arg, True)
    elif word == "paste" and arg == "formats":
        say("formats", " ".join(clip.mimeData().formats()))
    elif word == "paste":
        say("pasted", arg, describe(arg, clip.mimeData()))
    elif word == "quit":
        app.quit()


lines = Lines()
lines.came.connect(command)
threading.Thread(target=lambda: [lines.came.emit(l.strip()) for l in sys.stdin], daemon=True).start()
win.show()
QTimer.singleShot(400, lambda: say("ready"))
app.exec()
say("bye")
