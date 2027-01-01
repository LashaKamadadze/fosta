"""An attached photo goes without the place where it was taken (compose_photos.c): in the draft on the server, in what arrives, in what the server has of any upload; after
the program was started again, too, and when there is no connection for a while. Put back it goes as it is. What the camera wrote besides stays, and the picture.
  RUN=photo_place.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import base64, desks, kit, re, shutil, time
from kit import *
ana, beka = desks.ana, desks.beka
PHOTO = open(f"{TOP}/tests/data/photo/little.jpg", "rb").read()
PLACE = (b"GPSLatitude", b"2026:05:01")
EXIF_PLACE = b"\0\0\x05\x4f\0\0\0\x19"  # 54.36 seconds of the latitude, 1359/25

def scan(b): return b[b.rindex(b"\xff\xda"):]  # the picture itself
def without(b): return b and not any(x in b for x in PLACE + (EXIF_PLACE, b"Testcam", b"rdf:")) and scan(b) == scan(PHOTO)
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
        A.do(f'drop "{"Letter" if how == "picture" else "Send"}" {path}', 'expect "One photo goes without its location and camera details."')
        if how == "restart":
            A.tell("wait 3000"); A.kill(); A.start(wait=False)  # an end that nobody asked for: the letter lies open again
            check(until(lambda: A.tell('expect "One photo goes without its location and camera details."')[0], 15), "it is said after a restart as well"); A.a.shot("photo-restart")
        if how == "cut": A.tell("wait 3000"); A.line.set("on"); until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 40)
        if how == "back": A.do('click "Put them back"', 'expect "One photo shows where it was taken."')
        draft = until(lambda: next((e for e in desks.drafts() if e["subject"] == s and e["attachments"]), None), 30)
        right = (lambda b: b == PHOTO) if how == "back" else without
        if how != "back": check(draft and right(ana.blob(draft["attachments"][0]["blobId"])), f"{how}: the draft on the server has it without the place", draft and draft["attachments"])
        if not A.writing(): A.open("begun")
        goes(s, right, f"{how}: it arrives " + ("as it was" if how == "back" else "without the place"))
        A.a.shot(f"photo-{how}"); A.close()

@test()
def passed_on_and_filmed():
    """What came with a letter goes without its place when it is passed on: it is said, put back when that is wanted, and taken out again. A video like a photo. Opened again, the draft says it as well"""
    A = desks.A; A.line.set("on"); until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 30)
    film = open(f"{TOP}/tests/data/photo/film.mp4", "rb").read(); path = f"{DIR}/walk.mp4"
    with open(path, "wb") as f: f.write(film)
    if desks.begin("Filmed"):
        A.do(f'drop "Send" {path}', 'expect "One video goes without its location and camera details."', "key ctrl+enter", "wait 1500"); got = until(lambda: next(iter(beka.emails("Filmed", full=True)), None), 30)
        b = got and beka.blob(got["attachments"][0]["blobId"]); check(b and len(b) < len(film) and b"moov" in b and not any(x in b for x in (b"41.7151", b"GPSL", b"Testcam", b"udta", b"Tbilisi")), "a video arrives without the place", got and got["attachments"]); A.close()
    for how in ("left", "taken", "back"):
        s = f"Seen {how}"
        raw = (f"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: {s}\r\nMessage-ID: <seen{how}@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nLook.\r\n"
               "--b\r\nContent-Type: image/jpeg; name=seen.jpg\r\nContent-Disposition: attachment; filename=seen.jpg\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(PHOTO).decode().replace("\n", "\r\n") + "--b--\r\n").encode()
        deliver("ana", s, raw=raw); until(lambda: A.a.email(s), 30)
        A.do("cmd go-inbox", "wait 400", f'click "Outside, {s}" listitem', "wait 900", "cmd forward", "wait 500"); check(until(lambda: A.tell('expect "One photo goes without its location and camera details."')[0], 20), f"{how}: it is said"); A.a.shot(f"photo-seen-{how}")
        if how != "left": A.do('click "Put them back"', 'expect "One photo shows where it was taken."', "wait 1500")
        if how == "taken": A.do('click "Remove the location"', 'expect "One photo goes without its location and camera details."', "wait 1500")
        A.do('click "To" text', "type beka@example.org", "key enter", "wait 300")
        goes("Fwd: " + s, without if how != "back" else lambda b: b == PHOTO, f"{how}: it arrives " + ("without the place" if how != "back" else "as it came")); A.close()

@test()
def sent_at_once():
    """A photo that came as scan.bin, application/octet-stream, is passed on and sent before anybody can have looked at it: it waits for that, and goes without its place"""
    A = desks.A; A.line.set("on"); until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 30); s = "Scan"
    raw = (f"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: {s}\r\nMessage-ID: <scan@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nLook.\r\n"
           "--b\r\nContent-Type: application/octet-stream; name=scan.bin\r\nContent-Disposition: attachment; filename=scan.bin\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(PHOTO).decode().replace("\n", "\r\n") + "--b--\r\n").encode()
    deliver("ana", s, raw=raw); until(lambda: A.a.email(s), 30)
    A.do("cmd go-inbox", "wait 400", f'click "Outside, {s}" listitem', "wait 900", "cmd forward", "type beka@example.org", "key enter ctrl+enter")
    got = until(lambda: next(iter(beka.emails("Fwd: " + s, full=True)), None), 40); b = got and beka.blob(got["attachments"][0]["blobId"])
    check(b and without(b), "it arrives without the place", got and got["attachments"])

@test()
def in_the_signature():
    """A picture that is pasted into the signature goes to the server with it: without the place"""
    A = desks.A; at = PHOTO.index(b"http://ns.adobe.com/xap/") - 4; small = PHOTO[:at] + PHOTO[at + 2 + int.from_bytes(PHOTO[at + 2:at + 4], "big"):]; path = f"{DIR}/sign.html"  # without its XMP: the server takes no long signature
    check(EXIF_PLACE in small, "it says where")
    with open(path, "wb") as f: f.write(b'<p>Ana signs</p><img src="DATA:IMAGE/JPEG;BASE64,' + base64.b64encode(small) + b'">')
    A.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "ana@example.org"', "wait 400", 'click "Edit" button', "wait 400", 'click "Signature" text', f"clip text/html {path}", "key ctrl+v", "wait 2500"); A.a.shot("photo-signature")
    sign = until(lambda: next((i["htmlSignature"] for i in ana.ask("Identity/get", ids=None)["list"] if "Ana signs" in (i.get("htmlSignature") or "")), None), 30)
    m = sign and re.search(r"(?i)data:image/jpeg;base64,([^\"']+)", sign); b = m and base64.b64decode(m[1])
    check(b and without(b), "the server has the picture in the signature, without the place", sign and sign[:300]); A.do("key esc", "wait 200", "key esc", "wait 200")

if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__"]
    code = kit.run([])
    for d in (desks.A, desks.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
