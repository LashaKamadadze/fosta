"""Encrypted letters in a mailbox that somebody else shares, answered and passed on: Encrypt is on, it is asked before it goes off, and neither
what is typed nor what is quoted ever lies in the open with the server, in whose account ever.   RUN=shared_sealed.py tests/app/withdraw.sh"""
import base64, os, sys, time
sys.dont_write_bytecode = True
from kit import *
import kit

ana, beka, dato = Server("ana"), Server("beka"), Server("dato")
TOOL, WALL = DIR + "/tool", "sesame opens the vault"
def tool(home, *args, stdin=b""):
    os.makedirs(home, exist_ok=True)
    env = {**os.environ, "HOME": home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": home + "/config", "XDG_DATA_HOME": home + "/data", "XDG_CACHE_HOME": home + "/cache", "XDG_RUNTIME_DIR": home}
    r = subprocess.run([TOOL, *args], input=stdin, env=env, capture_output=True)
    if r.returncode: raise RuntimeError(f"tool {args}: {r.stderr[-300:]}")
    return r.stdout
def on_disk(words):
    """Whether the server ever had the words, also as base64 at any of its three beginnings: its journal and what was deleted included"""
    b = words.encode()
    ways, out = [b] + [base64.b64encode(b"x" * k + b)[4 if k else 0:-4] for k in range(3)], []
    for d, _, files in os.walk(os.environ["DIR"] + "/data"):
        for f in files:
            with open(os.path.join(d, f), "rb") as h: data = h.read()
            if any(w in data for w in ways): out.append(f)
    return out
def head(subject, frm, n): return (f"From: {frm}\r\nTo: Ana Test <ana@example.org>\r\nSubject: {subject}\r\nMessage-ID: <sealed{n}@example.org>\r\nDate: Sun, 27 Dec 2026 01:00:00 +0000\r\nMIME-Version: 1.0\r\n")
PLAN, seen = os.urandom(60000), set()
def mixed(name, data): return ("Content-Type: multipart/mixed; boundary=m\r\n\r\n--m\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n" + WALL + "\r\n--m\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=" + name
    + "\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(data).decode().replace("\n", "\r\n") + "--m--\r\n")
@test("437")
def sealed_and_shared():
    subprocess.run(f"gcc -std=gnu23 -O2 -w -DREAL_SECRETS -Isrc -o {TOOL} tests/pgp/tool.c src/pim/pgp*.c src/pim/smime*.c src/pim/mime*.c src/mail/plain.c src/pim/charset.c src/draw/inflate.c src/base/base.c src/base/loop.c src/sys/*.c src/crypto/*.c "
                   "-Wl,--unresolved-symbols=ignore-all -lm -lpthread", shell=True, check=True, cwd=TOP)
    home, others = f"{DIR}/sealed", f"{DIR}/elsewhere"
    a = App("sealed", size="1400x1000"); a.do('expect "Welcome to Fosta"'); a.quit()
    for who in ("beka", "dato"): tool(home, "generate", who.capitalize() + " Test", f"{who}@example.org", "")
    tool(others, "generate", "Ana Test", "ana@example.org", "")
    DATO, OUT = "Dato Test <dato@example.org>", "Outside <outside@example.net>"
    text = "Content-Type: text/plain; charset=utf-8\r\n\r\n" + WALL + "\r\n"
    seal = lambda subject, n, inner: tool(home, "letter", "pgp", "se", "dato@example.org", "", "beka@example.org", stdin=(head(subject, DATO, n) + inner).encode())
    letters = {"Sealed": seal("Sealed", 1, text), "Sealed file": seal("Sealed file", 2, mixed("plan.bin", PLAN)),
               "Not for me": tool(others, "letter", "pgp", "e", "ana@example.org", "", "ana@example.org", stdin=(head("Not for me", DATO, 3) + text).encode()),
               "Gpg file": (head("Gpg file", DATO, 4) + mixed("plan.pdf.gpg", PLAN).replace(WALL, "The plan is in the file")).encode()}
    letters["No key"] = tool(home, "letter", "pgp", "e", "dato@example.org", "", "beka@example.org", stdin=(head("No key", OUT, 5) + text).encode())
    ana.ask("Mailbox/set", create={"s": {"name": "Vault", "shareWith": {beka.id: {"mayReadItems": True}}}})
    for s, raw in letters.items():
        deliver("ana", s, raw=raw, mail_from="dato@example.org"); check(until(lambda: ana.email(s), 20), f"{s}: delivered")
        ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ana.box("Vault")["id"]: True}}})
    check(not on_disk(WALL), "the server cannot read them", on_disk(WALL))
    hers = len(ana.emails())
    a = App("sealed", size="1400x1000"); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 30); a.do("wait 300", 'click "Open the inbox"', "wait 300"); becomes(lambda: a.email("Gpg file"), "they are there", 30)
    writing = lambda: a.json("writing")
    n = 0
    for s in [x for x in letters if x != "No key"]:
        for how in ("reply", "forward", "field", "forward-file"):
            n += 1; w, what = f"typed{n} by the sea", f"{s}, {how}"
            a.do('click "Vault" treeitem', "wait 300", f'click "Dato Test, {s}" listitem', "wait 1500")
            if n % 4 == 1: a.shot(f"sealed-{n}-letter")
            if how == "field": a.do('click "Reply to Dato" button', "wait 400", f"type {w}")
            else:
                a.do(f"cmd {how}", "wait 600")
                if how != "reply": a.do("type dato@example.org,")
                a.do('click "Letter" text', f"type {w}")
            time.sleep(4); a.quiet(10); a.shot(f"sealed-{n}-{how}")
            if how == "forward" and s != "Gpg file": check(a.tell('expect "The original letter goes along encrypted. The recipient probably cannot open it."')[0], f"{what}: it says that the original stays encrypted")
            c = writing()
            if not check(len(c) == 1, f"{what}: one letter is open", c): continue
            if how == "forward-file" and not c[0]["encrypt"]: note(f"{what}: Encrypt off, on the server {on_disk(w)}")
            elif how == "field" and a.tell('expect "Open in full"')[0]: # there is no switch there
                check(c[0]["encrypt"] and a.tell('expect "Encrypted"')[0], f"{what}: Encrypt is on", c[0])
            else:
                check(c[0]["encrypt"], f"{what}: Encrypt is on", c[0])
                a.tell('click "More"'); a.tell('click "Sign and encrypt" menuitem'); a.tell("wait 200"); ok = a.tell('click "Encrypt" switch'); a.tell("wait 400")
                asked = a.tell('expect "Turn Encrypt off?" heading')[0]; a.shot(f"sealed-{n}-off")
                check(ok[0] and asked and writing()[0]["encrypt"], f"{what}: it is asked before it goes off", (ok, asked))
                a.tell('click "Keep it encrypted" button'); a.tell("wait 300")
                if a.tell('expect "Encrypt" switch')[0]: a.tell("key esc"); a.tell("wait 200")
                check(len(writing()) == 1 and writing()[0]["encrypt"], f"{what}: and stays on", writing())
            time.sleep(2); a.quiet(10)
            check(not on_disk(w) and not on_disk(WALL), f"{what}: nothing of it in the open with the server", (on_disk(w), on_disk(WALL)))
            a.do("key ctrl+enter", "wait 500"); a.shot(f"sealed-{n}-send")
            got = until(lambda: next((e for e in dato.emails(full=True) if e["id"] not in seen), None), 25)
            if not check(got, f"{what}: it goes", (a.model("none")["outbox"], writing())):
                a.tell("key esc"); a.shot(f"sealed-{n}-stays")
                for _ in range(3):
                    if not writing(): break
                    a.tell("key esc"); a.tell('click "Throw away" button'); a.tell("wait 400"); a.tell('click "Throw away" button'); a.tell("wait 400")
                continue
            seen.add(got["id"])
            raw = dato.blob(got["blobId"]); path = f"{DIR}/got.eml"
            with open(path, "wb") as f: f.write(raw)
            check(b"multipart/encrypted" in raw, f"{what}: it is encrypted", raw[:400])
            check(got["from"][0]["email"] == "beka@example.org", f"{what}: from oneself", got["from"])
            try: inner = tool(home, "open", path)
            except RuntimeError as e: inner = str(e).encode()
            check(w.encode() in inner, f"{what}: whoever it is for reads it", inner[:300])
            its = lambda data: any(base64.b64encode(b"x" * k + data)[4 if k else 0:-4] in inner.replace(b"\r\n", b"") for k in range(3)) or data in inner
            if how.startswith("forward"): # what was encrypted goes along as it came, and the composer says so; a file that is only named .gpg is a file
                check(its(PLAN[:3000]) if s == "Gpg file" else its(letters[s][letters[s].index(b"-----BEGIN PGP MESSAGE"):][:300]), f"{what}: the original is in it", (len(inner), inner[-300:]))
            time.sleep(2)
            check(not on_disk(w) and not on_disk(WALL), f"{what}: sent, and still nothing in the open", (on_disk(w), on_disk(WALL)))
            check(len(ana.emails()) == hers, f"{what}: nothing is left in the other account", len(ana.emails()))
    # Whoever has no key gets it in the open, and it says so; what was encrypted is not in it, and it lies with the one who writes
    for how in ("reply", "forward"):
        n += 1; w = f"typed{n} by the sea"
        a.do('click "Vault" treeitem', "wait 300", 'click "Outside, No key" listitem', "wait 1500", f"cmd {how}", "wait 600")
        if how == "forward": a.do("type outside@example.net,")
        a.do('click "Letter" text', f"type {w}"); time.sleep(4); a.quiet(10); a.shot(f"sealed-{n}-nokey")
        c = writing()[0]; note(f"No key, {how}: Encrypt {c['encrypt']}, with the server {on_disk(w)}")
        names = [x for x in ("The original letter was encrypted. outside@example.net has no key, so this one goes out unencrypted.", "The original letter was encrypted. Outside has no key, so this one goes out unencrypted.") if a.tell(f'expect "{x}"')[0]]
        check(c["encrypt"] or names, f"No key, {how}: encrypted, or it says that it goes out unencrypted", c)
        check(not on_disk(WALL) and len(ana.emails()) == hers and not any(w in v["value"] for e in ana.emails(full=True) for v in e["bodyValues"].values()), f"No key, {how}: what was encrypted is not in the open, and nothing lies in the other account", on_disk(WALL))
        for _ in range(3):
            if not writing(): break
            a.tell("key esc"); a.tell("wait 300"); a.tell('click "Throw away" button'); a.tell("wait 300")
    errors = [(x["email"], x["error"]) for x in a.model("none")["accounts"] if x["error"]]
    check(not errors, "no complaint", errors)
    a.quit()

sys.exit(kit.run([]))
