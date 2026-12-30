"""Run by net.sh. Opens every letter, answers it, forwards it, prints it, leaves through its parts: nothing
may be asked of the world. Then permits the pictures of one letter: only they may be asked for, and bare."""
import email, email.policy, glob, os, re, sys, time
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE + "/../live")
from kit import *
TOP = os.path.normpath(HERE + "/../../..")
HITS = DIR + "/hits"
OURS = re.compile(r" name (.*\.)?(example\.org|localhost) | name example\.net | ready$")  # signing in, and the server checking its sender
THE_SERVER = re.compile(r" by server( \||$)")  # asked by the process of Stalwart, as the recorder saw; no name is ever excused
def hits(since=0):
    return [l for l in open(HITS).read().splitlines() if float(l.split()[0]) >= since and not OURS.search(l) and not THE_SERVER.search(l)]

names = sys.argv[1:]
files = [f for f in sorted(glob.glob(os.environ.get("LETTERS", TOP + "/build/letters/eml") + "/*.eml")) if not os.path.basename(f).startswith("x-") and (not names or os.path.basename(f)[:-4] in names)]
until(lambda: os.path.exists(HITS) and "ready" in open(HITS).read(), 20)
ana = Server("ana")
for f in files:
    deliver("ana", "", raw=open(f, "rb").read())
until(lambda: len(ana.emails()) >= len(files), 60)
print(len(ana.emails()), "letters on the server", flush=True)
if "FAULT" in os.environ: # a fault of ours, made on purpose: pictures are loaded without permission. The run must turn red
    os.makedirs(DIR + "/one/config/fosta")
    open(DIR + "/one/config/fosta/settings", "w").write("undo_send = 3\nimages = %s\n" % os.environ["FAULT"])
a = App("one", size="1500x1200")
a.do('expect "Welcome to Fosta"')
sign_in(a, "ana")
until(lambda: a.tell('expect "Open the inbox"')[0], 20)
a.do("wait 300", 'click "Open the inbox"', "wait 1500", f"theme {os.environ.get('THEME', 'dark')}")
until(lambda: len(a.model()["emails"]) >= len(files), 60)
m = a.model()
print(len(m["emails"]), "letters in the program", flush=True)
before = time.time()
asked = 0
def clean(what):
    global asked
    h = hits(before)
    if len(h) > asked:
        print("  HIT", what, h[asked:][:8], flush=True)
        asked = len(h)
def away():
    a.tell("wait 100")
    if not a.tell('click "Throw away"')[0]:
        a.tell("key esc")
    a.tell("wait 80")
a.do("cmd go-inbox", "wait 300", "key j", "key enter", "wait 600")
for k in range(len(files)):
    clean(f"open {k}")
    for how in ("reply", "forward"):
        a.tell(f"cmd {how}"); a.tell("wait 200")
        clean(f"{how} {k}")
        away()
    if k % 6 == 0:
        a.tell("cmd print"); a.tell("wait 500"); a.tell("key esc"); a.tell("wait 150")
        clean(f"print {k}")
    a.tell("cmd next"); a.tell("wait 250")
opened = sum("seen" in e["flags"] for e in a.model()["emails"])
a.shot("last")
a.do("wait 2000")
counted = time.time()
h = hits(before)
results.append(("all", not h, f"nothing asked of the world while {opened} of {len(m['emails'])} letters were read, answered, forwarded", h[:10]))
print(opened, "of", len(m["emails"]), "opened,", len(h), "questions or connections")

# With permission
NOTHING_TO_SHOW = {"Following up"}  # only trackers, and a ground on a box without a size, which nobody sees: no button, but the letter says what was kept out
def in_letter(subject):  # what stands in the letters with this subject
    all_ = [email.message_from_bytes(open(f, "rb").read(), policy=email.policy.default) for f in files]
    return "".join(p.get_payload(decode=True).decode("utf-8", "replace") for m in all_ if m["Subject"] == subject for p in m.walk() if p.get_content_maintype() == "text")
def permit(subject, sender):
    t0 = time.time()
    a.do("cmd go-inbox", "wait 200", f"cmd search", "wait 200", f"type {subject}", "key enter", "wait 900")
    ok, why = a.tell(f'click "{sender}, {subject}"')
    a.tell("wait 800")
    a.shot("before-" + subject.replace(" ", "-"))
    early = hits(t0)
    print("before permission:", early or "nothing")
    results.append(("permit", not early, subject, early))
    t = time.time()
    ok2, why2 = a.tell('click "Show pictures"')
    if subject in NOTHING_TO_SHOW:
        results.append(("permit", not ok2 and a.tell('expect "A tracker from"')[0], f"{subject}: no button, and it says that a tracker was kept out", ok2))
    else:
        results.append(("permit", ok2, f"{subject}: Show pictures is offered", why2))
    a.tell("wait 3000")
    a.shot("after-" + subject.replace(" ", "-"))
    print(f"\n{subject}: opened {ok} {why}, permitted {ok2} {why2}")
    for l in hits(t):
        print("   ", l.split(" ", 1)[1])
    asks, text = [l.split(" ask GET ", 1)[1] for l in hits(t) if " ask " in l], in_letter(subject)
    results.append(("permit", bool(asks) == (subject not in NOTHING_TO_SHOW), f"{subject}: {'nothing' if subject in NOTHING_TO_SHOW else 'its pictures'} asked for", asks))
    for l in asks:
        what, _, heads = l.partition(" | ")
        host, path = what.split()[:2] # and " by" the program
        results.append(("permit", host + path in text.replace("&amp;", "&") and set(h.split(":")[0] for h in heads.split("; ")) <= {"User-Agent", "Accept-Encoding"}, f"{subject}: a picture of its own, asked for bare", l))
    if "THEN" in os.environ: # a command after which other pictures may come into sight, e.g. "size 420 1200 1"
        t = time.time()
        a.do(os.environ["THEN"], "wait 2000")
        a.shot("then-" + subject.replace(" ", "-"))
        print("   after", os.environ["THEN"], *[l.split(" ", 1)[1] for l in hits(t)], sep="\n    ")
        a.do("size 1500 1200 1", "wait 300")
    a.do("key esc", "wait 200", "key esc", "wait 200")
wanted = os.environ.get("PERMIT", "The first flush is in;Seventeen ways;Following up;Outlook vml background;Made for both").split(";")
for subject in wanted:
    src = ana.email(subject)
    if src:
        permit(subject, src["from"][0]["name"])
    elif not names:
        results.append(("permit", False, f"no letter is called {subject}", ""))
own = [l for l in open(HITS).read().splitlines() if THE_SERVER.search(l)]
print("\nleft out, asked by the server itself:", len(own), *sorted({" ".join(l.split()[1:3]) for l in own}))
inside = [" ".join(l.split()[1:3]) for l in own if before <= float(l.split()[0]) < counted]
print("of them while nothing was permitted:", len(inside), *sorted(set(inside)))
print("\nall questions and connections:", len(hits()), *hits(), sep="\n   ")
a.quit()
for r in results:
    if not r[1]: print("  NOT", *r[2:])
sys.exit(1 if [r for r in results if not r[1]] else 0)
