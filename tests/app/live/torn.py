"""328 and 332 from the outside. The program dies at the n-th growth of its store after "Send again" or "Let it be", not after so many ms; the
frame just written is torn, as after a power cut; and strange files lie among the kept ones when it starts.
  RUN=torn.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import desks, kit, posting, sealed_doubt, one_step
from kit import *
from desks import ana, beka, body
from posting import DOUBT, outbox, reset
from one_step import at_beka, in_sent, entries, quiet
MINE = []
def mine(fn): test()(fn); MINE.append(fn.__name__); return fn
def data(d): return next(p for p, _, n in os.walk(d.a.home) if p.endswith("/fosta") and any(x.endswith(".log") for x in n))
def end_of(path): # local.log has room put by behind its end, all zeros (521): the file does not grow with what is written
    with open(path, "rb") as f: return len(f.read().rstrip(b"\0"))
def sizes(d):
    p = data(d); return {f: end_of(os.path.join(p, f)) for f in os.listdir(p) if f.endswith(".log")}
def frames(path, at): # of the log, from there on: where each begins and ends. A frame says at its head how long it is, and that stands there in the open (store.c: seal_frame)
    with open(path, "rb") as f: raw = f.read()
    all = []
    while raw[at:at + 4] == b"FRAM": end = at + 28 + int.from_bytes(raw[at + 4:at + 8], "little") + 16; all.append((at, end)); at = end
    return all
def die_at_growth(d, line, nth):
    """The sizes before, and at the end. Dead within microseconds of the n-th growth, or after 2 s"""
    first = was = sizes(d); d.a.p.stdin.write((line + "\n").encode()); d.a.p.stdin.flush(); end, seen = time.time() + 2, 0
    while time.time() < end and seen < nth:
        try: now = sizes(d)
        except OSError: continue
        if now != was: seen += 1; was = now
    d.kill(); return first, sizes(d), seen
def came(s, before):
    """1: it has come since then. Or the doubtful first try had come already, and the server has passed over this one: a finished letter keeps its Message-ID (592)"""
    n = at_beka(s) - before; return n or int(at_beka(s) == 1 and one_step.dropped(s) > 0)
def judge(d, name, order, s, before, turn=""):
    until(lambda: entries(d, s) or in_sent(s), 30) # on a busy machine the first start is still reading
    e, went, there = entries(d, s), at_beka(s) - before, in_sent(s); doubt = len(e) == 1 and DOUBT in e[0]["error"]
    ok = (doubt and not went and not there) or (not e and there == 1 and (went if order == "let-be" else came(s, before)) == (order != "let-be"))
    check(ok, f"{name}{turn}: once, and what is said of it is true", (len(e), went, there, [x["error"][:60] for x in e]))
    return doubt, (len(e), went, there)

@mine
def dead_at_the_nth_write():
    d = posting.A; reset()
    if not os.path.exists(DIR + "/tool"): sealed_doubt.keys(d)
    for order, nth, tear in part((o, n, t) for o in ("do outbox-retry", "let-be") for n in (1, 2, 3, 4, 6) for t in ((0, 1, 40) if n == 1 else (0,))):
        reset(); name = f"Torn {order.split()[-1]} {nth} {tear}"; sealed = nth % 2 == 1
        s, w = (sealed_doubt if sealed else posting).doubtful(d, name, name.replace(" ", "").replace("-", "").lower())
        if not s: return
        quiet(d); time.sleep(2); before = at_beka(s)
        line = f'do outbox-retry "{s}"' if order.startswith("do") else f"let-be {s}"
        a, z, seen = die_at_growth(d, line, nth); grown = {f: (a.get(f, 0), z[f]) for f in z if z[f] != a.get(f, 0)}
        time.sleep(1.5); went = at_beka(s) - before # it may have been on its way when it was killed
        steps = {f: [b - a for a, b in frames(os.path.join(data(d), f), x)] for f, (x, y) in grown.items()}
        late = tear and (went or in_sent(s)) # the server had it before the kill came: no power cut takes back what the disk had to say before that, and what it is then is judged below
        if late: note(f"{name}: too late to be torn")
        elif tear:
            # The order and what the outbox says of it are one frame, and the longest. Before it may stand that the letter counts as sent (1107); behind it, in the same moment, what the worker noted before anything went
            # on the wire (1123, 1293). So it is not the last one that is torn, but that one: what stands before it is there, and what came after it is not
            own = steps.get("local.log", []); at = own.index(max(own)) if own else 0
            check(own and own[at] > 1000, f"{name}: the order is among what was written", (steps, grown))
            for f, (x, y) in grown.items():
                if steps[f]: os.truncate(os.path.join(data(d), f), x + sum(steps[f][:at + 1] if f == "local.log" else steps[f]) - tear)
            # and what waited in memory for the disk, which a start after a kill takes up, and rightly (ram_add in store.c): the power takes that, too
            for p, _, all in os.walk(d.a.home):
                for f in all if p.endswith("/fosta-open") else (): f.endswith(".line") and os.unlink(os.path.join(p, f))
        d.start(); quiet(d); doubt, what = judge(d, name, order, s, before)
        note(f"{name}: {seen} writes, {grown}, frames {steps}, {'in doubt as before' if doubt else 'done'} {what}")
        if tear and not late: check(doubt, f"{name}: the torn step has not happened at all", what)
        d.quit(); d.start(); quiet(d); judge(d, name, order, s, before, ", one more start")
        if sealed: sealed_doubt.closed(w, f"{name}: nothing in the open")
        if doubt: d.do(line); quiet(d); time.sleep(3); check(not entries(d, s) and in_sent(s) == 1 and (at_beka(s) - before if order == "let-be" else came(s, before)) == (order != "let-be"), f"{name}: chosen again, it is done", (entries(d, s), in_sent(s), at_beka(s) - before))
    reset()

@mine
def strange_files_among_the_kept():
    d = posting.A; reset()
    if not os.path.exists(DIR + "/tool"): sealed_doubt.keys(d)
    had = sealed_doubt.kept(d); s, w = sealed_doubt.doubtful(d, "Planted", "planted")
    if not s: return
    d.quit(); new = [f for f in sealed_doubt.kept(d) if f not in had]
    if not check(len(new) == 1, "one finished message is kept", new): return
    real, out = new[0], os.path.dirname(new[0]); base = os.path.basename(real); raw = open(real, "rb").read()
    check(w.encode() not in raw and b"multipart" not in raw and os.stat(real).st_mode & 0o77 == 0, "it is not readable, and only for its owner", oct(os.stat(real).st_mode))
    p = subprocess.Popen(["true"]); p.wait(); dead = p.pid; x = lambda n: f"{out}/{base}.new{dead}-{n}"
    outside = f"{DIR}/letters"; os.makedirs(outside, exist_ok=True); keep = f"{outside}/precious"; open(keep, "wb").write(b"precious")
    open(x(1), "wb").write(raw[:200]); os.symlink(keep, x(2)); os.symlink(real, x(3)); os.symlink(outside, x(4)); os.link(keep, x(5)); os.mkdir(x(6)); open(x(6) + "/in", "w").write("x"); os.mkfifo(x(7))
    open(x(8) + ".txt", "wb").write(b"x"); open(f"{out}/{base}.new{os.getpid()}-1", "wb").write(b"x"); open(f"{out}/{'a' * 40}", "wb").write(b"whole"); open(x(9), "wb").write(raw); os.chmod(x(9), 0)
    d.start(); quiet(d); lies = lambda f: os.path.lexists(f)
    check(not lies(x(1)), "the half-written one is gone")
    check(open(keep, "rb").read() == b"precious" and os.listdir(outside) == ["precious"], "nothing outside is touched, by a link or a hard link")
    check(all(lies(x(n)) for n in (2, 3, 4, 6, 7)) and lies(x(6) + "/in") and lies(x(8) + ".txt"), "links, directory, pipe and other names stay", [n for n in (2, 3, 4, 6, 7) if not lies(x(n))])
    check(lies(f"{out}/{base}.new{os.getpid()}-1") and lies(f"{out}/{'a' * 40}"), "that of a living process stays, and a finished one that nobody names")
    check(open(real, "rb").read() == raw, "and the finished message is as it was")
    note(f"unreadable copy: {'stays' if lies(x(9)) else 'gone'}, hard link: {'stays' if lies(x(5)) else 'gone'}")
    # Killed just before it got its name: it is the only copy there is, and the next start gives it its name (588)
    d.quit(); os.rename(real, x(20)); d.start(); quiet(d)
    check(not lies(x(20)) and lies(real) and open(real, "rb").read() == raw, "whole, needed and without its name: it has its name again")
    o = one_step.entries(d, s); check(o and o[0]["state"] == 2, "the letter is still in the outbox", o); sealed_doubt.closed(w, "and nothing goes in the open")
    d.do(f"let-be {s}"); time.sleep(5); d.quiet(); time.sleep(1)
    kind, text, _ = sealed_doubt.opened(ana, s); check(kind == "multipart/encrypted" and w in text, "with its name again it can be let be, encrypted", (kind, text[:100])); check(not lies(real), "and its file is gone then")
    reset()

if __name__ == "__main__":
    first = [t for t in kit.tests if t[0].__name__ == "two_computers"]
    kit.tests[:] = first + [t for t in kit.tests if t[0].__name__ in MINE and (not names or any(n in t[0].__name__ for n in names))]
    code = kit.run([])
    for d in (posting.A, posting.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
