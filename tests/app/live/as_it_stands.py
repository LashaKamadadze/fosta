"""Every letter arrives, once, as it stood on the sheet when Send was pressed, from and to whom it said: stories out of a seed. New letters, answers, answers to all,
forwarded, attached whole, redirected; files, pasted pictures, signed, encrypted, plain; closed and opened, killed, taken back, changed, sent once more.
  RUN=as_it_stands.py tests/app/withdraw.sh [SEED ...]      N=40 how many from BASE=1 on, when none is named      KIND=smime with certificates instead of OpenPGP keys"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import email, email.policy, hashlib, html, random
from email.message import EmailMessage
import kit, world
from kit import *
from world import *
import t1_start, withdraw, ways_out, bcc
from withdraw import make_keys
from ways_out import tool, drafts
MEDIA = TOP + "/tests/media/"
ACC = {"ana": ana, "beka": beka, "dato": bcc.dato}
S = lambda who: ACC[who]
A = lambda who: who if "@" in who else f"{who}@example.org"
def sha(b): return hashlib.sha256(b).hexdigest()[:12]
def words(s): return " ".join(re.sub(r"[\ufffc\u200b\ufeff]", " ", s).replace("\xa0", " ").split())
def bare(s): return re.sub(r"[>\s]+", "", re.sub(r"[\ufffc\u200b\ufeff\xa0]", " ", s))

# ── What lies in ana's mailbox to be answered and passed on ─────
FILES = {}   # sha: name, of all that is ever attached
def known(name, data): FILES[sha(data)] = name; return data
def pic(name): return known(name, open(MEDIA + name, "rb").read())
def base_letters():
    out = {}
    def put(key, m, to="ana@example.org", frm="Outside <outside@example.net>", cc=None):
        m["From"], m["To"], m["Subject"] = frm, to, f"Base {key}"
        if cc: m["Cc"] = cc
        m["Message-ID"] = f"<base.{key}.{os.getpid()}@example.net>"
        m["Date"] = email.utils.formatdate()
        raw = m.as_bytes(policy=email.policy.SMTP)
        for who in ACC:
            if A(who) in to + (cc or ""): deliver(who, f"Base {key}", raw=raw)
        out[key] = raw
    m = EmailMessage(); m.set_content("BASEplain first\n> BASEplain older\nBASEplain last ქართული\n\n-- \nOutside\n"); put("plain", m, "ana@example.org, dato@example.org")
    m = EmailMessage(); m.set_content("BASEpic with a picture"); m.add_alternative('<html><body><p>BASEpic with a <b>picture</b></p><p><img src="cid:image001.png@01DA7C.5B0A" width=20></p><p>BASEpic end</p></body></html>', subtype="html")
    m.get_payload()[1].add_related(pic("n2-8.png"), "image", "png", cid="<image001.png@01DA7C.5B0A>", filename="image001.png"); m.add_attachment(known("ხელშეკრულება 1.pdf", open(MEDIA + "images.pdf", "rb").read()), maintype="application", subtype="pdf", filename="ხელშეკრულება 1.pdf")
    put("pic", m, "ana@example.org", cc="dato@example.org, beka@example.org")
    m = EmailMessage(); m.set_content("BASElong"); long_ = "".join(f"<p>BASElong{i} some words that make it long &amp; <i>slanted</i></p>" for i in range(1500))
    m.add_alternative(f'<html><body>{long_}<img src="cid:big1@x"><p>BASElongend</p></body></html>', subtype="html"); m.get_payload()[1].add_related(pic("n0-16.png"), "image", "png", cid="<big1@x>"); put("long", m)
    m = EmailMessage(); m.set_content("BASEtwice"); m.add_alternative("<p>BASEtwice two files of one name</p>", subtype="html")
    for i in range(2): m.add_attachment(known("same.bin", (b"%d" % i) * 3000), maintype="application", subtype="octet-stream", filename="same.bin")
    # not an empty file: one that has to be fetched is said to be unreadable, and has to be taken out
    put("twice", m, "ana@example.org", frm='"Zaza, the \\"Great\\"" <zaza@example.net>')
    inner = EmailMessage(); inner["From"] = "x@example.net"; inner["To"] = "y@example.net"; inner["Subject"] = "Inner one"; inner.set_content("BASEinner words\n")
    m = EmailMessage(); m.set_content("BASEnest"); m.add_alternative("<div dir=rtl>BASEnest <span style='color:#aa0000'>coloured</span></div>", subtype="html"); m.add_attachment(inner); put("nest", m, "ana@example.org, beka@example.org")
    # As Apple Mail does it: words, a picture, words; and a picture with a cid that no HTML names
    raw = ("From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: Base apple\r\nMessage-ID: <base.apple.%d@example.net>\r\nDate: %s\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b1\r\n\r\n"
           "--b1\r\nContent-Type: text/plain; charset=us-ascii\r\n\r\nBASEapple one\r\n--b1\r\nContent-Type: image/png; name=shot.png\r\nContent-Disposition: inline; filename=shot.png\r\nContent-ID: <lost@y>\r\nContent-Transfer-Encoding: base64\r\n\r\n%s\r\n"
           "--b1\r\nContent-Type: text/plain; charset=us-ascii\r\n\r\nBASEapple two\r\n--b1--\r\n") % (os.getpid(), email.utils.formatdate(), base64.encodebytes(known("shot.png", open(MEDIA + "n0-4.png", "rb").read())).decode().replace("\n", "\r\n"))
    deliver("ana", "Base apple", raw=raw.encode()); out["apple"] = raw.encode()
    return out
NEEDS = {"plain": ["BASEplain first", "BASEplain older", "BASEplain last ქართული"], "pic": ["BASEpic with a picture", "BASEpic end"], "long": ["BASElong0 ", "BASElong777 ", "BASElong1499 ", "BASElongend"],
         "twice": ["BASEtwice two files of one name"], "nest": ["BASEnest coloured"], "apple": ["BASEapple one", "BASEapple two"]}
INLINE = {"pic": ["n2-8.png"], "long": ["n0-16.png"]}
ALONG = {"pic": ["ხელშეკრულება 1.pdf"], "twice": ["same.bin", "same.bin"], "nest": ["*eml"], "apple": ["shot.png"]}

# ── The person ──────────────────────────────────────────────────
class Story:
    def __init__(self, seed):
        self.seed, self.r, self.log = seed, random.Random(seed), []
        self.said, self.sent, self.how, self.key, self.subject = [], None, "", None, f"S{seed} "
    def do(self, *c):
        for x in c:
            ok, ans = app[0].tell(x)
            self.log.append(x if ok else f"{x}  !! {ans}")
            if not ok: raise RuntimeError(f"{x}: {ans}")
    def try_(self, c): ok, _ = app[0].tell(c); self.log.append(c if ok else f"({c})"); return ok
    def sheet(self): return app[0].json("sheet")
    def lies_open(self): return app[0].json("writing")
SAY = ["Dear Dato,", "გამარჯობა, როგორ ხარ?", "From here on", ".", "..dots", "a  double  space", "&amp; <b>not bold</b>", "wörld – “quoted” — €", "https://example.org/?a=1&b=2", "== =3D =", "x" * 130, "👩‍👩‍👧 emoji", "שלום עולם"]
def write_words(s, n):
    own = []
    for _ in range(n):
        w = s.r.choice(SAY) + f" w{s.r.randrange(10**6)}"
        s.do(f"type {w}", "key enter"); own.append(w)
    return own
def go_letter(s, how, key):
    s.do("key esc", "cmd go-inbox", "wait 250"); a = app[0]
    e = a.email(f"Base {key}", "ana")
    if not e: raise RuntimeError("no base letter " + key)
    s.do(f'click "{ {"twice": "Zaza, the"}.get(key, "Outside")}' + ("" if key == "twice" else f', Base {key}') + '" listitem', "wait 700", f'expect "Base {key}" heading', f"cmd {how}", "wait 700")
    until(lambda: s.lies_open(), 10)
def the_story(seed):
    s = Story(seed); r = s.r; a = app[0]
    how = r.choice(["compose", "compose", "reply", "reply-all", "forward", "forward", "forward-file", "redirect"]); key = r.choice(list(BASE)) if how != "compose" else None
    if how == "compose": s.do("key esc", "cmd go-inbox", "wait 200", "cmd compose", "wait 300")
    else: go_letter(s, how, key)
    if how in ("compose", "forward", "forward-file", "redirect"): s.do('click "To" text', f"type {A(r.choice(['beka', 'dato']))}", "key enter", "wait 100")
    if r.random() < .3: s.do("key ctrl+shift+c", "wait 100", f"type {A(r.choice(['beka', 'dato']))}", "key enter")
    if r.random() < .3: s.do("key ctrl+shift+b", "wait 100", f"type {A(r.choice(['beka', 'dato', 'ana']))}", "key enter")
    subject = f"S{seed} {how} {key or ''} საგანი".replace("  ", " ")
    s.do('click "Subject"', "key ctrl+a", f"type {subject}")
    own = []
    if how != "redirect":
        s.do('click "Letter" text', "key ctrl+home"); own += write_words(s, r.randrange(1, 5))
    changes = [x for x in ("file", "file", "samefile", "picture", "plain", "sender", "sign", "encrypt", "priority", "close", "restart", "kill", "sleep", "answered", "bothkinds") if r.random() < .22]; r.shuffle(changes)
    s.log.append("changes " + " ".join(changes))
    for ch in changes:
        a = app[0]
        if ch == "file": n = r.choice(["small.txt", "mid.bin", "big.bin", "ფაილი ერთი.txt"]); s.do(f'drop "Subject" {DIR}/f/{n}')
        elif ch == "samefile": s.do(f'drop "Subject" {DIR}/g/small.txt')
        elif ch == "picture" and how != "redirect" and not s.sheet()["plain"]:
            s.do('click "Letter" text', "key ctrl+end", f"clip image/png {MEDIA}n3-8.png", "key ctrl+v"); s.do("wait 700") if r.random() < .6 else None
        elif ch == "plain":
            s.do('click "More" button', "wait 200", 'click "Plain text" menuitem', "wait 300"); s.try_('click "Use plain text" button') if a.tell('expect "Use plain text" button')[0] else None; s.do("wait 300")
        elif ch == "sender":
            if not a.tell('expect "From" button')[0]: s.do('click "More" button', "wait 200", 'click "Choose the sender" menuitem', "wait 200")
            s.do('click "From" button', "wait 200", f'click "{r.choice(["ana.shop@example.org", "beka@example.org", "ana@example.org"])}" option', "wait 500")
        elif ch in ("sign", "encrypt"):
            s.do('click "More" button', "wait 200", 'click "Sign and encrypt" menuitem', "wait 250"); s.try_(f'click "{ch.capitalize()}" switch'); s.do("wait 200"); s.try_('click "Turn it off" button') if a.tell('expect "Turn it off" button')[0] else None; s.do("key esc", "wait 200")
            if not s.lies_open(): raise RuntimeError("closed by esc")
        elif ch == "priority": s.do('click "More" button', "wait 200", 'click "Ask for a read receipt" menuitem', "wait 200")
        elif ch == "sleep": s.do(f"wait {r.choice([1300, 3000])}")
        elif ch == "answered" and how in ("reply", "reply-all", "forward") and key != "long":
            s.try_('click "Show the quoted text" button'); s.do("wait 300", 'click "Quoted text" text', "key ctrl+end", "key enter", f"type INNER{seed} word", "wait 200")
        elif ch == "close":
            before = s.sheet(); s.do('click "Letter" text') if how != "redirect" else None; s.do("wait 300"); s.try_('click "Close and keep the draft" button'); s.do("wait 900")
            if s.lies_open(): s.do(f'click "{subject}" tab', "wait 500") if a.tell(f'expect "{subject}" tab')[0] else None
            else:
                d = until(lambda: next((e for e in a.emails(subject) if "draft" in e["flags"]), None), 10)
                if not d: raise RuntimeError("the draft is gone")
                s.do(f"draft {d['id']}", "wait 700"); until(lambda: s.lies_open(), 10)
            compare_sheets(s, before, s.sheet(), "closed and opened")
        elif ch in ("restart", "kill"):
            s.do(f"wait {r.choice([300, 1500, 4000]) if ch == 'restart' else r.choice([2500, 4000])}"); before = s.sheet() # what was typed in the last second or two before a sudden end is lost, by design
            if ch == "kill": a.kill()
            else: a.quit()
            app[0] = a = App("one"); until(lambda: [x["state"] for x in a.model("none")["accounts"]] == [0, 0], 20); s.log.append(ch)
            if not until(lambda: s.lies_open(), 4):
                d = until(lambda: next((e for e in a.emails(subject) if "draft" in e["flags"]), None), 10)
                if not d: raise RuntimeError("after a new start the letter is nowhere")
                s.do(f"draft {d['id']}", "wait 700"); until(lambda: s.lies_open(), 10)
            s.do("wait 800"); s.do(f'click "{subject}" tab', "wait 500") if a.tell(f'expect "{subject}" tab')[0] else None
            compare_sheets(s, before, s.sheet(), ch)
    a = app[0]
    s.do("wait 500") if r.random() < .5 else None
    s.how, s.key, s.subject, s.own = how, key, subject, own
    send(s)
    if r.random() < .35:
        s.do("wait 900"); after = r.choice(["same", "more", "drop"])
        if s.try_('click "Undo" button'):
            until(lambda: s.lies_open(), 5); s.do("wait 500"); s.log.append("undone: " + after); compare_sheets(s, s.sent, s.sheet(), "taken back"); s.first = s.sent
            if after == "more" and how != "redirect": s.do('click "Letter" text', "key ctrl+home"); write_words(s, 1)
            if r.random() < .3: s.do("wait 2500")
            send(s)
    elif r.random() < .2:
        s.do("wait 100"); how_ = r.choice(["kill", "quit"]); getattr(app[0], how_)(); s.log.append(f"{how_} right after Send"); app[0] = App("one")
        if until(lambda: s.lies_open(), 3): # what could not be made certain lies open again, and says so
            check(app[0].tell('expect "This letter was not sent: Fosta closed before it could go."')[0], f"seed {seed}: open again after {how_}, and says why"); check(how_ == "kill", f"seed {seed}: who quits has sent it"); compare_sheets(s, s.sent, s.sheet(), "open again"); send(s)
    return s
def send(s):
    """Ctrl+Enter, and every question answered as somebody would who wants it to go"""
    a = app[0]; s.try_('click "Subject"'); s.do("wait 150"); s.sent = s.sheet(); s.do("key ctrl+enter"); end = time.time() + 40; asked = []
    while time.time() < end:
        s.try_("wait 150")
        w = s.lies_open()
        if not w: return
        q = s.sheet()
        if q["asks"]:
            asked += [x for x in q["asks"] if x not in asked]
            if a.tell('expect "Send anyway" button')[0]: s.do("wait 600"); s.try_('click "Send anyway" button'); continue
            s.log.append(f"stops: {q['asks']}"); s.stopped = q["asks"]; return
        if q["error"] and a.tell('expect "Keep writing" button')[0]: s.log.append("refused: " + q["error"]); s.stopped = [q["error"]]; a.shot(f"stands-{s.seed}-refused"); return
        s.sent = q if q["body"] == s.sent["body"] else s.sent
    s.stopped = ["it neither goes nor says why"]; a.shot(f"stands-{s.seed}-hangs")

def compare_sheets(s, was, now, when):
    """What was closed and comes back is the same letter"""
    bad = []
    if bool(was["answers"]) != bool(now["answers"]): bad.append(f"what it answers: {was['answers']} is {now['answers']} now")
    for k in ("from", "name", "to", "cc", "bcc", "reply", "subject", "plain", "sign", "encrypt", "priority", "receipt", "redirect"):
        if was[k] != now[k]: bad.append(f"{k}: {was[k]!r} is {now[k]!r} now")
    for k in ("body", "sig", "quote"):
        if bare(was[k]) != bare(now[k]): bad.append(f"{k}: {was[k][-200:]!r} is {now[k][-200:]!r} now")
    f = lambda x: sorted((y["name"], y["size"], bool(y["cid"]) and not was["plain"]) for y in x["files"])
    if f(was) != f(now) and not (was["whole"] or now["whole"]): bad.append(f"files: {f(was)} are {f(now)} now")
    if [y["error"] for y in now["files"] if y["error"]]: bad.append(f"file errors {now['files']}")
    if bad: check(False, f"seed {s.seed}: {when}: the same letter", " | ".join(bad)); show(s)

# ── What came ───────────────────────────────────────────────────
def show(s): print("      " + " / ".join(s.log)[:3000], flush=True)
def opened(raw, sheet):
    """The letter inside, when it is encrypted or signed"""
    m = email.message_from_bytes(raw, policy=email.policy.default)
    kind = m.get_content_type()
    if sheet["encrypt"]:
        path = f"{DIR}/{os.getpid()}.eml"; open(path, "wb").write(raw)
        got = tool("open" if kind == "multipart/encrypted" else "smime-open", path)
        i = email.message_from_bytes(got, policy=email.policy.default)
        if i.get_content_type() == "multipart/signed": i = i.get_payload()[0]
        return m, i
    if kind == "multipart/signed": return m, m.get_payload()[0]
    return m, m
def text_of(h): return words(html.unescape(re.sub(r"<[^>]*>", " ", re.sub(r"(?s)<style.*?</style>", " ", h))))
def leaves(m):
    if m.get_content_type() == "message/rfc822" or not m.is_multipart(): yield m; return
    for p in m.get_payload(): yield from leaves(p)
def judge(s):
    sh, bad = s.sent, []
    want = sorted({x.lower() for k in ("to", "cc", "bcc") for x in sh[k]})
    came = {}
    for who, srv in ACC.items():
        inbox = srv.box(role="inbox")["id"]
        came[who] = [e for e in srv.emails(s.subject, full=False) if inbox in e["mailboxIds"]]
    for who in ACC:
        n = sum(x in (A(who), f"{who}.shop@example.org") for x in want); n = min(n, 1) if who != "ana" else n
        if not came[who] and sh["from"] in (A(who), f"{who}.shop@example.org") and os.environ.get("STALWART_IS") == "0": continue # to oneself: Stalwart 0.15 takes the one in Sent for it ("Skipping duplicate message")
        if len(came[who]) != n and not (who == "ana" and n and len(came[who]) >= 1): bad.append(f"{who} has it {len(came[who])} times, wanted {n}")
    seen = 0
    for who, es in came.items():
        for e in es[:1]: seen += 1; bad += inside(s, sh, S(who).blob(e["blobId"]), who, False)
    author = "beka" if sh["from"].startswith("beka") else "ana"
    sentbox = [e for e in S(author).emails(s.subject) if S(author).box(role="sent")["id"] in e["mailboxIds"]]
    if len(sentbox) != 1: bad.append(f"in Sent of {author} {len(sentbox)} times")
    else: bad += inside(s, sh, S(author).blob(sentbox[0]["blobId"]), "Sent", True)
    for who in ("ana", "beka"):
        d = [e for e in S(who).emails(s.subject) if "$draft" in e["keywords"]]
        if d: bad.append(f"{len(d)} drafts are left with {who}")
    if app[0].json("model none")["outbox"]: bad.append(f"the outbox: {app[0].json('model none')['outbox']}")
    return bad
def inside(s, sh, raw, who, own):
    bad = []; m, i = opened(raw, sh); say = lambda x: bad.append(f"[{who}] {x}")
    P = lambda k: sorted(a.addr_spec.lower() for h in m.get_all(k, []) for a in h.addresses)
    if P("From") != [sh["from"]] or m["From"].addresses[0].display_name != sh["name"]: say(f"from {m['From']}, the sheet said {sh['name']} {sh['from']}")
    for k, h in (("to", "To"), ("cc", "Cc"), ("reply", "Reply-To")):
        if P(h) != sorted(x.lower() for x in sh[k]): say(f"{h} is {P(h)}, the sheet said {sh[k]}")
    if own and P("Bcc") != sorted(x.lower() for x in sh["bcc"]): say(f"Bcc in Sent is {P('Bcc')}, the sheet said {sh['bcc']}")
    if not own and re.search(rb"(?im)^(bcc|x-fosta-\S*):", raw.split(b"\r\n\r\n")[0]): say("a header that nobody is to see")
    if (m["Subject"] or "").strip() != sh["subject"].strip(): say(f"subject {m['Subject']!r}")
    if bool(m["Disposition-Notification-To"]) != sh["receipt"]: say("the receipt")
    kind = m.get_content_type()
    if sh["sign"] and not sh["encrypt"] and kind != "multipart/signed": say(f"signed, and it is {kind}")
    # A word of it stands by itself. Four letters alone turn up by chance in some millions of an encrypted letter
    for found in re.findall(rb"(?<![A-Za-z0-9+/=])(?:BASE|INNER)[a-z0-9]*(?![A-Za-z0-9+/=])", raw) if sh["encrypt"] else []: say(f"{found.decode()} in the open")
    if not sh["encrypt"] and not sh["sign"] and kind in ("multipart/signed", "multipart/encrypted"): say(f"it is {kind}")
    L = list(leaves(i)); T = [p for p in L if p.get_content_type() == "text/plain" and not p.get_filename() and p.get_content_disposition() != "attachment"]; H = [p for p in L if p.get_content_type() == "text/html" and not p.get_filename() and p.get_content_disposition() != "attachment"]
    plain = "\n".join(p.get_content() for p in T); rich = "\n".join(p.get_content() for p in H)
    if bool(H) == sh["plain"]: say(f"plain is {sh['plain']}, and there are {len(H)} HTML parts")
    for name, got in (("text", plain), ("html", text_of(rich))):
        if name == "html" and sh["plain"]: continue
        g = bare(got)
        for k in ("body", "sig", "quote"):
            lines = [bare(l) for l in sh[k].split("\n") if bare(l)]
            miss = [l for l in lines if l not in g]
            if miss: say(f"{name} lacks {len(miss)} lines of {k}: {miss[:3]}")
        for l in [bare(x) for x in sh["body"].split("\n") if bare(x) and re.search(r"w\d+$", x)]:
            if g.count(l) != 1: say(f"{name} has {l[:60]} {g.count(l)} times")
    if sh["plain"] and words(plain).replace(" ", "") != "": # nothing more than stood there
        more = bare(plain); 
        for k in ("body", "sig", "quote"):
            for l in sorted((bare(x) for x in sh[k].split("\n")), key=len, reverse=True):
                if l: more = more.replace(l, "", 1)
        if more.strip("-") : say(f"text has more than the sheet: {more[:200]!r}")
    files = [p for p in L if p not in T and p not in H]
    got = []
    for p in files:
        d = p.get_payload(decode=True) if p.get_content_type() != "message/rfc822" else None
        got.append((p.get_filename() or "", None if d is None else sha(d), p))
    wants = [(f["name"], f) for f in sh["files"]]
    if sh["whole"]: wants.append(("*eml", None))
    if len(wants) != len(got): say(f"files {[(g[0], g[1]) for g in got]}, the sheet said {[w[0] for w in wants]}")
    left = list(got)
    for name, f in wants:
        hit = next((g for g in left if g[0] == name or (name == "*eml" and g[2].get_content_type() == "message/rfc822") or (f and f["cid"] and (g[2]["Content-ID"] or "").strip("<>") == f["cid"])), None)
        if not hit: say(f"the file {name} is not in it: {[(g[0], g[1]) for g in left]}"); continue
        same_ = next((g for g in left if f and g[0] == name and g[1] and g[2].get_payload(decode=True) is not None and len(g[2].get_payload(decode=True)) == f["size"]), hit)
        left.remove(same_)
        if same_[1] and same_[1] not in FILES: say(f"the bytes of {name} are nobody's: {same_[1]} {len(same_[2].get_payload(decode=True))}")
        if same_[1] and name and f and FILES.get(same_[1]) not in (name, None) and not name.startswith("Picture") and not name.startswith("image001"): say(f"{name} has the bytes of {FILES[same_[1]]}")
        if f and f["cid"] and rich and f"cid:{f['cid']}" in rich and (same_[2]["Content-ID"] or "").strip("<>") != f["cid"]: say(f"the picture {name} has another cid")
    for c in set(re.findall(r"""cid:([^"'\s>]+)""", rich)):
        if not any((p["Content-ID"] or "").strip("<>") == c for p in files): say(f"an empty frame: cid {c}")
    if s.key and not sh["whole"] and bare(sh["quote"]):
        for w_ in NEEDS[s.key]:
            if bare(w_) not in bare(plain) or (rich and bare(w_) not in bare(text_of(rich))): say(f"the letter it is about lacks {w_!r}")
        if rich:
            for f in INLINE.get(s.key, []):
                if not any(g[1] == next(k for k, v in FILES.items() if v == f) for g in got): say(f"its picture {f} is not there")
    if own is False and s.how in ("forward", "redirect") and s.key:
        for f in ALONG.get(s.key, []):
            if f != "*eml" and not any(FILES.get(g[1]) == f for g in got): say(f"its file {f} does not go along")
    if s.how.startswith("reply") and not (m["In-Reply-To"] or "").startswith("<base."): say(f"In-Reply-To {m['In-Reply-To']}")
    return bad

BASE = {}
@test("sheet")
def stories():
    global BASE
    make_keys("ana", "beka", "dato") if os.environ.get("KIND") != "smime" else make_keys()
    if os.environ.get("KIND") == "smime":
        bcc.certificates("ana", "beka", "dato"); app[0].quit(); app[0] = App("one")
    until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 15)
    os.makedirs(DIR + "/f", exist_ok=True); os.makedirs(DIR + "/g", exist_ok=True); r = random.Random(7)
    for n, d in (("f/small.txt", b"small one\r\n.\r\nFrom me\n"), ("f/mid.bin", r.randbytes(90000)), ("f/big.bin", r.randbytes(2500000)), ("f/ფაილი ერთი.txt", "ტექსტი\n".encode()), ("g/small.txt", b"SMALL two\r\n.\r\nFrom me\n")): open(f"{DIR}/{n}", "wb").write(known(n.split("/")[1], d))
    pic("n3-8.png")
    def admin(path, body, method):
        q = urllib.request.Request(URL + path, data=json.dumps(body).encode(), method=method, headers={"Authorization": "Basic " + base64.b64encode(b"admin:admin-secret").decode(), "Content-Type": "application/json"}); return json.loads(urllib.request.urlopen(q).read())
    if os.environ.get("STALWART_IS") == "1":
        ask = lambda what, **args: admin("/jmap/", {"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [[what, args, "0"]]}, "POST")["methodResponses"][0][1]
        who = next(x for x in ask("x:Account/get", ids=None)["list"] if x["name"] == "ana"); ask("x:Account/set", update={who["id"]: {"aliases": {"0": {"name": "ana.shop", "domainId": who["domainId"]}}}})
    else: admin("/api/principal/ana", [{"action": "addItem", "field": "emails", "value": "ana.shop@example.org"}], "PATCH")
    ids = ana.ask("Identity/get", ids=None)["list"]
    ana.ask("Identity/set", update={ids[0]["id"]: {"htmlSignature": "<p><b>Ana of the mill</b></p>", "textSignature": "Ana of the mill"}})
    got = ana.ask("Identity/set", create={"x": {"name": "Shop, Ana", "email": "ana.shop@example.org", "htmlSignature": "<p>The shop</p>", "replyTo": [{"name": None, "email": "orders@example.org"}]}})
    if not got.get("created"): note(f"no second identity: {got}")
    BASE = base_letters()
    until(lambda: all(app[0].email(f"Base {k}", "ana") for k in BASE), 20); restart(); app[0].do("wait 1000")
    seeds = [int(x) for x in names if x.isdigit()] or list(range(int(os.environ.get("BASE", 1)), int(os.environ.get("BASE", 1)) + int(os.environ.get("N", 40))))
    todo = []
    for seed in seeds:
        s = None; t = time.time()
        try: s = the_story(seed)
        except (RuntimeError, EOFError, TimeoutError, ValueError) as e:
            s = s or last_story[0]; check(False, f"seed {seed}: the story went to its end", str(e)[:900]); s and show(s); app[0].shot(f"stands-{seed}-broken")
            if app[0].p.poll() is not None: app[0] = App("one")
            tidy(); continue
        if getattr(s, "stopped", None): note(f"seed {seed}: does not go: {s.stopped}"); show(s); tidy(); continue
        def there():
            b = judge(s); return not b
        ok = until(there, 25, .5); b = [] if ok else judge(s)
        check(ok, f"seed {seed} ({s.how} {s.key}): it arrives as it stood", " | ".join(b)[:1500])
        if not ok: show(s); app[0].shot(f"stands-{seed}")
        else: todo.append(s)
        tidy()
        if len(todo) > 4: later(todo.pop(0))
    time.sleep(5)
    for s in todo: later(s)
def later(s):
    """Some letters later it is still so; then it makes room in the list"""
    b = judge(s); check(not b, f"seed {s.seed}: and stays so", " | ".join(b)[:900])
    for srv in ACC.values(): ids = [e["id"] for e in srv.emails(s.subject)]; ids and srv.ask("Email/set", destroy=ids)
last_story = [None]
_init = Story.__init__
def _keep(self, seed): _init(self, seed); last_story[0] = self
Story.__init__ = _keep
def tidy():
    a = app[0]
    for _ in range(6):
        if not a.json("writing"): break
        a.tell('click "Keep writing" button') if a.tell('expect "Keep writing" button')[0] else None
        a.tell('click "Throw away" button'); a.tell("wait 300")
        if a.json("writing"): a.tell("key esc"); a.tell("wait 300")

if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ in ("two_accounts", "stories")]
    code = kit.run([]); world.end(); sys.exit(code)
