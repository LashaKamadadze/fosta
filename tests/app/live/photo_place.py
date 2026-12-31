"""An attached photo goes without the place where it was taken (compose_photos.c): in the draft on the server, in what arrives, in what the server has of any upload; after
the program was started again, too, and when there is no connection for a while. Put back it goes as it is. What the camera wrote besides stays, and the picture.
  RUN=photo_place.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import desks, kit, shutil, time
from kit import *
ana, beka = desks.ana, desks.beka
PHOTO = open(f"{TOP}/tests/data/photo/little.jpg", "rb").read()
PLACE = (b"GPSLatitude", b"2026:05:01")

def without(b): return b and len(b) == len(PHOTO) and b != PHOTO and not any(x in b for x in PLACE) and b"Testcam" in b and b[-600:] == PHOTO[-600:]
def goes(s, right, what):
    desks.A.do("key ctrl+enter", "wait 1500")
    got = until(lambda: next(iter(beka.emails(s, full=True)), None), 30)
    check(got and len(got["attachments"]) == 1 and right(beka.blob(got["attachments"][0]["blobId"])), what, got and got["attachments"])

@test()
def the_place_stays_here():
    desks.two_desks(); A = desks.A; path = f"{DIR}/walk.jpg"
    with open(path, "wb") as f: f.write(PHOTO)
    for how in ("plain", "restart", "cut", "back", "picture"):
        s = f"Walk {how}"
        A.line.set("on"); until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 30)
        if not desks.begin(s): continue
        if how == "cut": A.line.set("cut"); until(lambda: A.a.model("none")["accounts"][0]["state"] != 0, 25)
        A.do(f'drop "{"Letter" if how == "picture" else "Send"}" {path}', 'expect "The location was removed from one photo."')
        if how == "restart":
            A.tell("wait 3000"); A.kill(); A.start(wait=False)  # an end that nobody asked for: the letter lies open again
            check(until(lambda: A.tell('expect "The location was removed from one photo."')[0], 15), "it is said after a restart as well"); A.a.shot("photo-restart")
        if how == "cut": A.tell("wait 3000"); A.line.set("on"); until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 40)
        if how == "back": A.do('click "Put it back"', 'expect "One photo shows where it was taken."')
        draft = until(lambda: next((e for e in desks.drafts() if e["subject"] == s and e["attachments"]), None), 30)
        right = (lambda b: b == PHOTO) if how == "back" else without
        if how != "back": check(draft and right(ana.blob(draft["attachments"][0]["blobId"])), f"{how}: the draft on the server has it without the place", draft and draft["attachments"])
        if not A.writing(): A.open("begun")
        goes(s, right, f"{how}: it arrives " + ("as it was" if how == "back" else "without the place"))
        A.a.shot(f"photo-{how}"); A.close()

if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__"]
    code = kit.run([])
    for d in (desks.A, desks.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
