"""Pictures of the places that a server has nothing for: light and dark, 100 and 150 %, English and Georgian, wide and 420 px. looks.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
import kit
from kit import *
@test()
def looks():
    a = App("one"); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 500"); a.quit()
    for lang in ("en", "ka"):
        with open(a.home + "/config/fosta/settings", "a") as f: f.write(f"language = {lang}\n")
        a = App("one"); a.do("wait 800")
        for theme in ("dark", "light"):
            a.do(f"theme {theme}")
            for w, h, s in ((1300, 800, 1), (1300, 800, 1.5), (420, 800, 1)):
                a.do(f"size {w} {h} {s}", "wait 200")
                for view in ("calendar", "contacts"):
                    a.do(f"cmd go-{view}", "wait 400"); a.shot(f"{view}-{lang}-{theme}-{w}-{s}")
        a.quit()
sys.exit(kit.run([]))
