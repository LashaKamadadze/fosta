"""A row dragged out of the window while the letter still lies on the server (337): no empty file is ever handed over, it says
that it is still loading, and the second try gives the whole letter.  RUN=drag_slow.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import glob, kit, world
from kit import *
from world import *
import t1_start  # signs in

def freeze(on): os.kill(int(open(os.environ["DIR"] + "/pid").read()), signal.SIGSTOP if on else signal.SIGCONT)
def handed(a): return {os.path.basename(p): os.path.getsize(p) for p in glob.glob(a.home + "/fosta-open/drag-*/*.eml")}
def a_letter(subject):
    deliver("ana", subject, text=" ".join(f"word{i}" for i in range(4000)) + "\n", frm="Beka Test <beka@example.org>", mail_from="beka@example.org")
    a = app[0]
    until(lambda: a.email(subject, "ana"), 15); a.quiet()
    a.do("cmd go-inbox", "wait 500")
    return a, f'"Beka Test, {subject}" listitem'

@test("337")
def while_the_server_is_silent():
    a, row = a_letter("Out slowly")
    try:
        freeze(True)
        a.do("key j", "key x", "wait 200", f"dragover {row} -40 300", "wait 700")
        check(not handed(a), "nothing is handed over before it is here", handed(a))
        a.do("release", 'expect "Still loading. Drag it out again in a moment."'); a.shot("drag-loading")
    finally: freeze(False)
    got = until(lambda: handed(a), 15)
    check(got and list(got.values())[0] == len(ana.source("Out slowly")), "then it is whole", (got, len(ana.source("Out slowly"))))
    a.do("wait 300", f"dragover {row} -40 300", "wait 300", "release", 'absent "Still loading. Drag it out again in a moment."')

@test("337")
def while_the_server_is_gone():
    a, row = a_letter("Not out")
    before = handed(a)
    server("stop")
    becomes(lambda: all(x["state"] in (1, 2, 4) for x in a.model("none")["accounts"]), "the program notices that the server is gone", 20)
    a.do(f"dragover {row} -40 300")
    check(until(lambda: a.tell('expect "The letter could not be loaded."')[0], 15), "it says so"); a.shot("drag-gone")
    a.do("release")
    check(handed(a) == before, "and hands over nothing", handed(a))
    server("start")

names = sys.argv[1:]
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts" or (t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names)))]
sys.exit(kit.run([]))
