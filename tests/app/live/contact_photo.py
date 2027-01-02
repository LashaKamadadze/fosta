"""502: the photo of a contact. What is chosen, changed, cropped or taken away here is so on the server, and stays; seen by plain JMAP, by CardDAV and on a second computer.
A file that somebody else gave is never made anew by us, and comes back as it was when a change is undone.   RUN=contact_photo.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
import struct, zlib
import kit, moody
from kit import *
ana, beka = Server("ana"), Server("beka")
RED, GREEN, BLUE, GOLD = (200, 30, 40), (20, 150, 60), (30, 60, 200), (220, 170, 20)
app, two = [None], [None]

# ── Pictures, and what the servers say ──────────────────────────
def png(name, tone, w=400, h=480, noise=0):
    """One colour in the middle, another one around it; noise: so many bytes that make the file larger"""
    part = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
    row = lambda y: b"\0" + b"".join(bytes(tone if w // 4 < x < w * 3 // 4 and h // 4 < y < h * 3 // 4 else (240, 240, 240)) for x in range(w))
    b = b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + part(b"IDAT", zlib.compress(b"".join(row(y) for y in range(h)))) + (part(b"teXt", os.urandom(noise)) if noise else b"") + part(b"IEND", b"")
    with open(f"{DIR}/{name}.png", "wb") as f: f.write(b)
    return b
def blob(s, i): return s.http(s.session["downloadUrl"].replace("{accountId}", s.id).replace("{blobId}", i).replace("{name}", "x").replace("{type}", "application/octet-stream"))
def cards(s=ana, name=None): return [c for c in s.ask("ContactCard/get", ids=None)["list"] if name is None or c.get("name", {}).get("full") == name]
def media(s, name):
    """The pictures of the only contact of that name: {key: (kind, type, bytes)}. One that was replaced between the two questions is asked for again; one that the card still names has to be there"""
    before = None
    while True:
        c = cards(s, name)
        if len(c) != 1: return f"{len(c)} contacts"
        try: return {k: (m["kind"], m.get("mediaType"), blob(s, m["blobId"]) if m.get("blobId") else base64.b64decode(m["uri"].split("base64,")[1])) for k, m in (c[0].get("media") or {}).items()}
        except RuntimeError as e:
            if not str(e).startswith("404") or c[0]["media"] == before: raise
            before = c[0]["media"]; note(f"{name}: a picture was replaced while it was asked for")
def photo(name, s=ana):
    m = media(s, name); p = [x for x in m.values() if x[0] == "photo"] if isinstance(m, dict) else []
    return p[0][2] if len(p) == 1 else None if not p else "more than one"
def dav(name, s=ana):
    """What CardDAV gives to other programs"""
    for user in (s.user, f"{s.user}%40example.org"):
        r = urllib.request.Request(f"{URL}/dav/card/{user}/default/", method="REPORT", headers={"Content-Type": "application/xml", "Depth": "1", "Authorization": s.auth},
                                   data=b'<c:addressbook-query xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:carddav"><d:prop><c:address-data/></d:prop></c:addressbook-query>')
        try: text = urllib.request.urlopen(r).read().decode().replace("&#13;", "").replace("\r", "").replace("\n ", "")
        except urllib.error.HTTPError: continue
        for card in text.split("BEGIN:VCARD")[1:]:
            if f"FN:{name}\n" in card:
                m = re.search(r"\nPHOTO[^\n]*?base64\\?,([^\n]*)", card); return base64.b64decode(m[1]) if m else None
    return "no such card"
def size(b):
    """Of a JPEG"""
    i = 2
    while isinstance(b, bytes) and b[:2] == b"\xff\xd8" and i < len(b):
        if b[i + 1] in (0xC0, 0xC1, 0xC2): h, w = struct.unpack(">HH", b[i + 5:i + 9]); return w, h
        i += 2 + struct.unpack(">H", b[i + 2:i + 4])[0]
def here(name, a=None):
    p = [c for c in (a or app[0]).json("people") if c["name"] == name]
    return p[0] if len(p) == 1 else {}
def looks(name, tone, a=None):
    t = here(name, a).get("tone")
    return t is not None and all(abs((t[2] >> 16 - 8 * i & 255) - tone[i]) < 14 for i in range(3)) if tone else t is None and bool(here(name, a))
def drawn(tone, a=None):
    """How many points of the window have this colour, on every fourth line"""
    a = a or app[0]; f = f"{DIR}/drawn.png"; a.tell(f"shot {f}"); b = open(f, "rb").read(); w, h, _, kind = struct.unpack(">IIBB", b[16:26]); step = {2: 3, 6: 4}[kind]; i, data = 8, b""
    while i < len(b): n = struct.unpack(">I", b[i:i + 4])[0]; data += b[i + 8:i + 8 + n] if b[i + 4:i + 8] == b"IDAT" else b""; i += 12 + n
    raw, up, found = zlib.decompress(data), bytearray(w * step), 0
    for y in range(h):
        at = y * (w * step + 1); how, line = raw[at], bytearray(raw[at + 1:at + 1 + w * step])
        if how == 2: line = bytearray((x + u) & 255 for x, u in zip(line, up))
        elif how: 
            for k in range(len(line)):
                l, u, c = line[k - step] if k >= step else 0, up[k], up[k - step] if k >= step else 0; p = l + u - c
                line[k] = line[k] + (l if how == 1 else (l + u) // 2 if how == 3 else min((abs(p - l), 0, l), (abs(p - u), 1, u), (abs(p - c), 2, c))[2]) & 255
        up = line
        if y % 4 == 0: found += sum(1 for k in range(0, len(line), step) if all(abs(line[k + j] - tone[j]) < 16 for j in range(3)))
    return found
def seen(name, role=""): return app[0].tell(f'expect "{name}" {role}'.strip())[0]
def ready(a): until(lambda: all(x["state"] == 0 for x in a.model("none")["accounts"]), 20)
def enter(home, user="ana"):
    a = App(home); a.do('expect "Welcome to Fosta"'); sign_in(a, user)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], f"{user} is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300"); ready(a)
    return a
def again(how="quit"):
    if how == "kill": app[0].kill()
    else: app[0].quit()
    app[0] = App("one"); return app[0]
def made(name, s=ana, **more):
    book = s.ask("AddressBook/get", ids=None)["list"][0]["id"]
    r = s.ask("ContactCard/set", create={"x": {"@type": "Card", "version": "1.0", "uid": f"photo-{name.replace(' ', '-')}", "name": {"full": name}, "addressBookIds": {book: True}, **more}})
    assert r.get("created"), r
    return r["created"]["x"]["id"]
def inside(b, kind="photo"): return {"@type": "Media", "kind": kind, "mediaType": "image/png", "uri": "data:image/png;base64," + base64.b64encode(b).decode()}
def patch(name, **p): i = cards(ana, name)[0]["id"]; r = ana.ask("ContactCard/set", update={i: {k.replace("__", "/"): v for k, v in p.items()}}); assert i in (r.get("updated") or {}), r
def said(): return [x["error"] for x in app[0].model("none")["accounts"] if x.get("error")]
def ours(name, tone, what):
    """On the server, for other programs, here and on the second computer"""
    b = until(lambda: isinstance(photo(name), bytes) and photo(name), 12); check(size(b) == (320, 384), f"{what}: the server has it, as large as a stamp needs", (size(b), type(b), said())); note(f"{what}: {len(b or b'')} bytes")
    check(dav(name) == b, f"{what}: CardDAV gives the same bytes", (type(dav(name)), len(b or b"")))
    app[0].quiet(); time.sleep(1.5); check(looks(name, tone), f"{what}: it stands here", here(name))
    if not becomes(lambda: looks(name, tone, two[0]), f"{what}: and on the second computer", 40): print(here(name, two[0]))
    return b
for n, c in (("red", RED), ("green", GREEN), ("blue", BLUE), ("gold", GOLD)): png(n, c)

@test("502")
def begins(): app[0] = enter("one"); two[0] = enter("two"); app[0].do("cmd go-contacts", "wait 300")

@test("502")
def chosen_changed_and_taken_away():
    """With the form, as a person does it: a new contact, another photo cropped for it, none"""
    a = app[0]
    a.do("cmd new-contact", "wait 300", 'click "Name" text', "type Plain photo", f'drop "Choose a photo" {DIR}/red.png'); until(lambda: seen("Fit the photo into the stamp"), 20)
    a.do('click "Use this photo" button', "wait 600", 'click "Add contact" button', "wait 500"); ours("Plain photo", RED, "chosen for a new contact"); n = drawn(RED); check(n > 600, "drawn in the list and on the card, though the contact has no address", n)
    again(); check(until(lambda: looks("Plain photo", RED), 20), "after another start it is there", here("Plain photo")); ready(app[0]); time.sleep(2); check(looks("Plain photo", RED), "and stays"); a = app[0]
    a.do("cmd go-contacts", "wait 300", 'click "Plain photo"', "wait 300", 'click "Edit" button', "wait 400", f'drop "Choose a photo" {DIR}/green.png'); until(lambda: seen("Fit the photo into the stamp"), 20)
    first = photo("Plain photo"); a.do("key plus", "wait 100"); a.tell('click "Use this photo" button'); a.do("wait 600"); a.shot("photo-changed"); a.do('click "Save" button', "wait 500")
    until(lambda: photo("Plain photo") not in (first, None), 12); b = ours("Plain photo", GREEN, "changed"); check(b != first, "it is another one")
    a.do("wait 300", 'click "Edit" button', "wait 400", 'click "Remove photo" button', "wait 200", 'click "Save" button', "wait 500")
    becomes(lambda: media(ana, "Plain photo") == {}, "taken away: it is gone from the server", 12) or note(str(media(ana, "Plain photo"))[:200]); check(dav("Plain photo") is None, "and for CardDAV")
    a.quiet(); time.sleep(1.5); check(looks("Plain photo", None), "and here"); becomes(lambda: looks("Plain photo", None, two[0]), "and on the second computer", 40)
    # and back again, twice each way
    for turn in (1, 2):
        a.do("cmd undo", "wait 300"); until(lambda: photo("Plain photo") == b, 12); check(photo("Plain photo") == b and looks("Plain photo", GREEN), f"undone, {turn}: it is there again, the same bytes", (said(), type(photo("Plain photo"))))
        a.do("cmd redo", "wait 300"); becomes(lambda: photo("Plain photo") is None and looks("Plain photo", None), f"done again, {turn}: gone", 12)
    check(not said(), "nothing was refused", said()); again(); time.sleep(3); check(looks("Plain photo", None), "after another start there is none")

@test("502")
def somebody_elses_file():
    """A large file that came from another program: nothing we change beside it touches it, and what is undone brings it back to the byte"""
    a = app[0]; big = png("theirs", BLUE, 900, 700, 150000); logo = png("logo", GOLD, 64, 64)
    made("Theirs", media={"7": inside(big), "l": inside(logo, "logo")}, phones={"1": {"@type": "Phone", "number": "123"}})
    a.do("cmd refresh"); becomes(lambda: looks("Theirs", BLUE), "it is seen here", 30); t = here("Theirs")["tone"]; check(max(t[:2]) <= 512, "small in memory", t)
    whole = lambda: isinstance(media(ana, "Theirs"), dict) and sorted(x[0] for x in media(ana, "Theirs").values()) == ["logo", "photo"] and photo("Theirs") == big and [x[2] for x in media(ana, "Theirs").values() if x[0] == "logo"] == [logo]
    check(whole(), "as it was put there")
    a.do('do contact-edit "Theirs" words', "wait 300"); becomes(lambda: "words" in json.dumps(cards(ana, "Theirs")[0].get("notes")), "the notes have changed", 12); check(whole(), "the picture not, nor the logo", str(media(ana, "Theirs"))[:200])
    a.do(f'do contact-photo "Theirs" {DIR}/red.png', "wait 300"); becomes(lambda: size(photo("Theirs")) == (320, 384), "another photo, in the place of the old one", 12)
    check(isinstance(media(ana, "Theirs"), dict) and [x[2] for x in media(ana, "Theirs").values() if x[0] == "logo"] == [logo], "the logo is still there"); a.quiet(); time.sleep(1.5); check(looks("Theirs", RED), "seen here", here("Theirs"))
    a.do("cmd undo"); becomes(whole, "undone: their own file is back, to the byte", 12); a.quiet(); time.sleep(1.5); check(looks("Theirs", BLUE), "and seen here", here("Theirs"))
    a.do('do contact-delete "Theirs"', "wait 200"); becomes(lambda: not cards(ana, "Theirs"), "deleted", 15); a.do("cmd undo"); becomes(lambda: photo("Theirs") == big, "undone: it comes back with their file", 15) or note(str(media(ana, "Theirs"))[:200])
    check(not said(), "nothing was refused", said())

@test("502")
def without_a_line():
    """Chosen while the server cannot be reached, killed, begun again: it is seen all the time, and goes out when there is a line. Meanwhile another program changes the same contact"""
    a = app[0]; made("Offline"); made("Meanwhile", media={"1": inside(png("old", GOLD))}); a.do("cmd refresh"); becomes(lambda: looks("Meanwhile", GOLD) and here("Offline"), "both are here", 30); a.quiet(); a.quit()
    moody.moody = m = moody.Moody(); f = f"{DIR}/one/data/fosta/accounts.json"; j = json.load(open(f)); u = j["accounts"][0]["url"]; j["accounts"][0]["url"] = re.sub(r"^\w+://[^/]*", m.base, u); json.dump(j, open(f, "w"))
    a = app[0] = App("one"); ready(a); becomes(lambda: looks("Meanwhile", GOLD), "through the other door they are here", 20)
    m.set("all:503"); a.do(f'do contact-photo "Offline" {DIR}/green.png', f'do contact-photo "Meanwhile" {DIR}/red.png', "do contact-new \"Fresh\" f@example.net", f'do contact-photo "Fresh" {DIR}/blue.png', "wait 1200")
    want = {"Offline": GREEN, "Meanwhile": RED, "Fresh": BLUE}; every = lambda: all(looks(n, t) for n, t in want.items())
    check(every(), "seen at once"); a.kill(); a = app[0] = App("one"); check(until(every, 20), "killed: seen at the next start, still without the server", [(n, here(n)) for n in want])
    raw = b"".join(open(os.path.join(d, x), "rb").read() for d, _, xs in os.walk(f"{DIR}/one/data") for x in xs); clear = [w for w in (b"data:image/jpeg", b"\xff\xd8\xff\xe0\0\x10JFIF", base64.b64encode(b"\xff\xd8\xff\xe0\0\x10JFIF")[:12], b"\x89PNG\r\n\x1a\n", b"iVBORw0KGgo") if w in raw]
    check(len(raw) > 5000 and not clear, "on the disk nobody can read it", (clear, len(raw))); note(f"{len(raw)} bytes on the disk; JFIF by itself in it: {raw.count(b'JFIF')}")  # four letters alone come by chance as well: once in 4 GB of what is sealed
    patch("Meanwhile", phones={"1": {"@type": "Phone", "number": "555"}}, media={"n": inside(png("newer", GOLD, 100, 120)), "l": inside(png("logo2", GOLD, 32, 32), "logo")})
    time.sleep(1); check(every(), "still so"); m.set(""); a.do("cmd refresh")
    for n in want: becomes(lambda: size(photo(n)) == (320, 384), f"{n}: with a line it goes out, and it is the only photo", 40) or note(str(media(ana, n))[:200])
    c = cards(ana, "Meanwhile")[0]; check("555" in json.dumps(c.get("phones")) and sorted(x[0] for x in media(ana, "Meanwhile").values()) == ["logo", "photo"], "what the other program did meanwhile is kept", str(c)[:300])
    a.quiet(); time.sleep(2); check(every(), "and it is seen here", [(n, here(n)) for n in want]); check(not said(), "nothing was refused", said()); a.quit()
    json.dump({**j, "accounts": [{**j["accounts"][0], "url": u}]}, open(f, "w")); app[0] = App("one"); ready(app[0])

@test("502")
def imported_and_moved():
    """Cards with photos out of a file; one of them moves to another account; a card without a photo gets one from a file, one that has one keeps it"""
    a = app[0]; kept = png("kept", GOLD, 300, 360, 5000); made("Kept", emails={"1": {"@type": "EmailAddress", "address": "kept@example.net"}}, media={"1": inside(kept)}); a.do("cmd refresh"); becomes(lambda: looks("Kept", GOLD), "one is here with a photo", 30)
    card = lambda n, p: f"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:{n}\r\nEMAIL:{n.lower().replace(' ', '')}@example.net\r\nPHOTO;ENCODING=b;TYPE=PNG:{base64.b64encode(open(f'{DIR}/{p}.png', 'rb').read()).decode()}\r\nEND:VCARD\r\n"
    with open(DIR + "/cards.vcf", "w") as f: f.write(card("Import A", "red") + card("Import B", "green") + card("Kept", "blue"))
    a.do(f'do contacts-import "{DIR}/cards.vcf"', "wait 300"); a.quiet()
    for n, t in (("Import A", RED), ("Import B", GREEN)): becomes(lambda: size(photo(n)), f"{n}: its photo is on the server", 20); a.quiet(); time.sleep(1); check(looks(n, t), f"{n}: and here", here(n))
    check(photo("Kept") == kept, "the one that had a photo keeps it")
    a.do(f'do contacts-export "{DIR}/out.vcf"')
    until(lambda: os.path.exists(DIR + "/out.vcf"), 20)  # written beside the window, and it is there whole or not at all
    check(open(DIR + "/out.vcf").read().count("PHOTO") >= 3, "exported they have their photos")
    a.do("cmd settings", 'click "Accounts" tab', 'click "Add an account" button', "wait 400"); sign_in(a, "beka"); becomes(lambda: seen("Open the inbox"), "beka is in too", 20); a.do("wait 300", 'click "Open the inbox"', "wait 600"); ready(a)
    moved, big = photo("Import A"), kept; hers = next(x["email"] for x in a.model("none")["accounts"] if x["email"].startswith("beka"))
    a.do(f'do contact-move "Import A" {hers}', f'do contact-move "Kept" {hers}', "wait 300")
    for n, b in (("Import A", moved), ("Kept", big)): becomes(lambda: photo(n, beka) == b and not cards(ana, n), f"{n}: moved to another account with its very file", 40) or note(str((media(beka, n), len(cards(ana, n)), said()))[:300])
    a.quiet(); time.sleep(2); check(looks("Kept", GOLD) and looks("Import A", RED), "and both are seen here", (here("Kept"), here("Import A"))); check(not said(), "nothing was refused", said())

@test("502")
def only_to_read():
    """An address book that beka shares with us for reading only: the photo is seen; one that is chosen all the same is refused, said, and hers is there again"""
    a = app[0]; dato = Server("dato"); hers = png("hers", GREEN, 200, 240); made("Shared one", dato, media={"1": inside(hers)}); book = dato.ask("AddressBook/get", ids=None)["list"][0]["id"]
    r = dato.ask("AddressBook/set", update={book: {"shareWith": {ana.id: {"mayRead": True}}}}); check(book in (r.get("updated") or {}), "shared", r)
    a.do("cmd refresh"); 
    if not becomes(lambda: looks("Shared one", GREEN), "seen here", 70): return
    a.do(f'do contact-photo "Shared one" {DIR}/red.png', "wait 500"); a.quiet(); becomes(lambda: said(), "it is said that this may not be", 15); note(str(said())); check(photo("Shared one", dato) == hers, "on the server nothing has changed")
    becomes(lambda: looks("Shared one", GREEN), "and the real one is seen again", 20) or note(str(here("Shared one")))

if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__"]  # not those of moody.py
    names = sys.argv[1:]
    code = kit.run(["begins"] + (names or [f.__name__ for f, _ in kit.tests if f.__module__ == "__main__"]))
    for x in (app[0], two[0]):
        if x and x.p.poll() is None: x.quit()
    sys.exit(code)
