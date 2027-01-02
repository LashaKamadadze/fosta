"""351, what is beside it: ordinary letters of each kind are answered at once from the notification; a letter that was deleted meanwhile; Fosta locked;
the program ended or killed right after the answer. Words are never lost, nothing encrypted is answered in the clear, nothing shows while locked.
  ONLY="a_home part ..." RUN=audit/note_ways.py tests/app/closing.sh"""
import os, signal, sys
here = os.path.dirname(os.path.abspath(__file__))
src = open(here + "/note_sealed.py").read().split('\n@test("351")')[0]
exec(compile(src.replace("os.path.abspath(__file__)", repr(here + "/note_sealed.py"), 1), "note_sealed.py", "exec"))
os.makedirs(os.environ["SHOTS"], exist_ok=True)
def begin(name):
    s = Screen(name); s.d.ask("start_notes()"); time.sleep(1); return s
def told(d, subject, raw, key=True):
    had = int(d.ask("len(notes.got)")); deliver("ana", subject, raw=raw, mail_from="beka@example.org" if key else "outside@example.net")
    if not check(until(lambda: int(d.ask("len(notes.got)")) > had, 20), f"{subject}: a notification comes"): return None
    return d.ask("notes.got[-1]['id']"), any("reply" in a for a in eval(d.ask("notes.got[-1]['actions'][::2]")))
def answer(d, n, words): d.ask(f"notes.NotificationReplied({n[0]}, '{words}')")
def arrived(words, who=None): return [e["subject"] for e in (who or beka).emails(full=True) if words in body(e) and "$draft" not in e["keywords"]]
def put_away(d):
    for _ in range(3):
        if not d.find("Throw away", "button"): break
        d.press("Throw away", "button"); time.sleep(.6)
def multi(subject, *parts, kind="mixed"): return (head(subject) + f"Content-Type: multipart/{kind}; boundary=f\r\n\r\n" + "".join(f"--f\r\n{p}\r\n" for p in parts) + "--f--\r\n").encode()
HTML = "Content-Type: text/html; charset=utf-8\r\n\r\n"
PDF = 'Content-Type: application/pdf\r\nContent-Disposition: attachment; filename="menu.pdf"\r\n\r\n%PDF-1.4 x'
ICS = 'Content-Type: text/calendar; method=REQUEST\r\n\r\nBEGIN:VCALENDAR\r\nMETHOD:REQUEST\r\nVERSION:2.0\r\nPRODID:x\r\nBEGIN:VEVENT\r\nUID:nw1\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:20270301T100000Z\r\nSUMMARY:Tea\r\nORGANIZER:mailto:beka@example.org\r\nATTENDEE:mailto:ana@example.org\r\nEND:VEVENT\r\nEND:VCALENDAR'
@test("351")
def ordinary():
    """The other way round: what is plainly not encrypted goes at once, without a window"""
    keys(); s = begin("ordinary"); d = s.d
    signed = tool("letter", "pgp", "s", "beka@example.org", "", "ana@example.org", stdin=(head("Ord signed") + TEXT + "Hello\r\n").encode())
    first = head("Ord thread"); its = f"<note{n[0]}@example.org>"
    kinds = [("Ord plain", (head("Ord plain") + TEXT + "Hello\r\n").encode()), ("Ord html", (head("Ord html") + HTML + "<p>Hello</p><img src='https://x.example/a.png'>").encode()),
             ("Ord both", multi("Ord both", TEXT + "Hello", HTML + "<p>Hello</p>", kind="alternative")), ("Ord pdf", multi("Ord pdf", TEXT + "The menu", PDF)), ("Ord invitation", multi("Ord invitation", TEXT + "Come", ICS)),
             ("Ord list", (head("Ord list", more="List-Id: <l.example>\r\nList-Unsubscribe: <https://x.example/u>\r\n") + TEXT + "News\r\n").encode()), ("Ord signed", signed),
             ("Ord thread", (first + TEXT + "One\r\n").encode()), ("Re: Ord thread", (head("Re: Ord thread", more=f"In-Reply-To: {its}\r\nReferences: {its}\r\n") + TEXT + "Two\r\n").encode()),
             ("Ord lost", (head("Ord lost", more=f"In-Reply-To: <never-seen@example.org>\r\nReferences: {its} <never-seen@example.org>\r\n") + TEXT + "Three\r\n").encode())]
    try:
        d.close_window(); time.sleep(1.5); seen = []
        for i, (subject, raw) in enumerate(kinds):
            n_ = told(d, subject, raw); words = f"ordinary {SEEN[i]} answer"
            if not n_: continue
            if subject == "Ord lost":  # an earlier letter is in no mailbox of ours, and Ana has a key: nobody can tell whether that one was encrypted, so it is shown before it goes
                answer(d, n_, words); opened = until(lambda: d.windows() and any(words in str(x[2]) for x in d.nodes()), 25); time.sleep(5)
                check(opened, f"{subject}: the words stand in an open letter"); check(not arrived(words), f"{subject}: not sent unasked", arrived(words))
                check(any("is not in your mailbox, so Fosta cannot tell whether it was encrypted" in x[1] for x in d.nodes()), f"{subject}: and it says why")
                seen.append((subject, "offered" if n_[1] else "NOT offered", "a window opens")); d.shot(os.environ["SHOTS"] + f"/ways-{i}.png"); put_away(d); d.close_window(); time.sleep(1)
                continue
            t = time.time(); answer(d, n_, words); got = until(lambda: arrived(words), 25); w = bool(d.windows())
            seen.append((subject, "offered" if n_[1] else "NOT offered", "at once" if got and not w else "a window opens" if w else "nothing"))
            check(got and not w, f"{subject}: answered at once, without a window", (got, w)); check(len(got or []) == 1, f"{subject}: once", got)
            if w: d.shot(os.environ["SHOTS"] + f"/ways-{i}.png"); put_away(d); d.close_window(); time.sleep(1)
        note(str(seen))
    finally: s.end()
@test("351")
def deleted_meanwhile():
    """The letter goes away on another computer between the notification and the answer: nobody knows then what is answered"""
    keys(); s = begin("deleted"); d = s.d
    try:
        d.close_window(); time.sleep(1.5)
        for i, (subject, raw, secret) in enumerate((("Gone secret", with_file("Gone secret", "plan.pdf.gpg"), True), ("Gone sealed", tool("letter", "pgp", "se", "beka@example.org", "", "ana@example.org", stdin=(head("Gone sealed") + TEXT + "Inside\r\n").encode()), True), ("Gone plain", (head("Gone plain") + TEXT + "Hello\r\n").encode(), False))):
            n_ = told(d, subject, raw); words = f"vanished {SEEN[i]} answer"
            if not n_: continue
            ana.ask("Email/set", destroy=[ana.email(subject)["id"]]); time.sleep(3); answer(d, n_, words)
            opened = until(lambda: d.windows() and any(words in str(x[2]) for x in d.nodes()), 15); time.sleep(5)
            d.windows() and d.shot(os.environ["SHOTS"] + f"/ways-gone-{i}.png"); enc = any(x[1] == "Encrypted" for x in d.nodes()) if d.windows() else None
            note(f"{subject}: opened {bool(opened)}, Encrypted {enc}, on the server {on_disk(words)}, arrived {arrived(words)}")
            check(opened, f"{subject}: the words stand in an open letter"); check(not arrived(words), f"{subject}: not sent unasked")
            if secret: check(not on_disk(words), f"{subject}: nothing of it on the server in the clear", on_disk(words))
            put_away(d); d.close_window(); time.sleep(1)
    finally: s.end()
@test("351")
def locked():
    keys(); s = begin("lockedn"); d = s.d
    try:
        d.press("Settings"); time.sleep(.4); d.press("Privacy"); time.sleep(.4); d.press("Set a passphrase"); time.sleep(.4); s.type("correct horse\tcorrect horse\n"); time.sleep(2.5)
        d.press("Lock now"); time.sleep(.8); check(d.find("Unlock"), "it is locked")
        for i, (subject, raw, secret) in enumerate((("Locked plain", (head("Locked plain") + TEXT + "Hello\r\n").encode(), False), ("Locked secret", with_file("Locked secret", "plan.pdf.gpg"), True))):
            n_ = told(d, subject, raw); words = f"behind {SEEN[i]} lock"
            if not n_: continue
            had = int(d.ask("len(notes.got)")); title = d.ask("(notes.got[-1]['title'], notes.got[-1]['body'])"); check(subject not in title and "Beka" not in title, f"{subject}: the notification names nobody", title)
            answer(d, n_, words); time.sleep(9); nodes = d.nodes(); d.shot(os.environ["SHOTS"] + f"/ways-locked-{i}.png")
            show = [x[:3] for x in nodes if any(w in str(x[1]) + str(x[2]) for w in (words, subject, "Beka", "beka@", "Encrypted"))]
            check(not show and any("Unlock" in x[1] for x in nodes), f"{subject}: nothing shows while it is locked", show); titles = " ".join(d.windows()); check(subject not in titles, "nor in the title of a window", titles)
            later = d.ask("[(n['title'], n['body']) for n in notes.got][%d:]" % had); check(words not in later and subject not in later, "nor in what is said about it", later); note(f"{subject}: said {later}")
            if secret: check(not arrived(words) and not on_disk(words), f"{subject}: not sent, and not on the server", (arrived(words), on_disk(words)))
            else: check(until(lambda: arrived(words), 20), f"{subject}: sent at once all the same")
        # Unlocked it is said, and with nothing open it comes forward by itself. The passphrase is typed once more on top: none of it lands there
        unsent = lambda subject: [x[:3] for x in d.nodes() if f"“Re: {subject}” was not sent yet" in str(x[1]) + str(x[2])]
        words = f"behind {SEEN[1]} lock"; its = lambda: [str(x[2]) for x in d.nodes() if words in str(x[2])]
        s.type("correct horse\ncorrect horse"); until(lambda: not d.find("Unlock"), 8); d.shot(os.environ["SHOTS"] + "/ways-unlocked.png")
        check(until(its, 12), "unlocked: it comes forward by itself, with its words", [x[:3] for x in d.nodes()][-20:]); check(unsent("Locked secret"), "and it says that it was not sent", [x[:3] for x in d.nodes()][-20:]); d.shot(os.environ["SHOTS"] + "/ways-forward.png"); check(any(x[1] == "Encrypted" for x in d.nodes()), "to be encrypted")
        check(not any("horse" in str(x[2]) for x in d.nodes()), "no key of the passphrase lies in it", its()); time.sleep(4); check(not on_disk(words), "and still nothing of it on the server"); put_away(d)
        # The same with another letter open: that one keeps its place, a message and the tab say what waits
        d.press("New letter"); time.sleep(.8); s.type("\thalf written\tmy own words"); time.sleep(.5); d.press("Settings"); time.sleep(.4); d.press("Privacy"); time.sleep(.4); d.press("Lock now"); time.sleep(.8); check(d.find("Unlock"), "locked again")
        words = f"behind {SEEN[2]} lock"; n_ = told(d, "Locked third", with_file("Locked third", "plan.pdf.gpg")); answer(d, n_, words); time.sleep(9); d.shot(os.environ["SHOTS"] + "/ways-locked-2.png")
        check(not unsent("Locked third") and not d.find("half written"), "nothing of it on the lock", [x[:3] for x in d.nodes()])
        s.type("correct horse\ncorrect horse"); until(lambda: not d.find("Unlock"), 8); check(until(lambda: unsent("Locked third"), 5), "unlocked: it says at once what was not sent", [x[:3] for x in d.nodes()][-20:]); time.sleep(4); d.shot(os.environ["SHOTS"] + "/ways-unlocked-busy.png"); said = unsent("Locked third"); note(f"{said}")
        check(d.find("Open", "button") and any(x[1] == "Re: Locked third" for x in d.nodes()), "with Open, and its tab", [x[:3] for x in d.nodes()][-20:]); check(not its(), "it does not come in front of the open letter"); check(any(str(x[2]).strip() == "my own words" for x in d.nodes()), "and that one has its own words and no others", [x[:3] for x in d.nodes()][-20:])
        d.press("Open", "button"); check(until(its, 6), "Open brings it", [x[:3] for x in d.nodes()][-20:]); d.shot(os.environ["SHOTS"] + "/ways-opened.png"); check(any(x[1] == "Encrypted" for x in d.nodes()), "to be encrypted"); check(not arrived(words) and not on_disk(words), "not sent, and not on the server")
    finally: s.end()
@test("351")
def ended_right_after():
    """SIGTERM, Quit in the tray and kill -9 some moments after the answer. Killed, only what had been written down can be there; it must never be in the clear"""
    keys()
    for k, (how, wait_, secret) in enumerate((("term", 0, True), ("term", .03, False), ("term", .4, True), ("tray", .05, True), ("tray", 0, False), ("kill", .3, True), ("kill", .3, False), ("kill", 2, True))):
        s = begin(f"right{k}"); d = s.d; subject, words = f"Right {k}", f"hurried {SEEN[k]} answer"
        try:
            d.close_window(); time.sleep(1.5)
            n_ = told(d, subject, with_file(subject, "plan.pdf.gpg") if secret else (head(subject) + TEXT + "Hello\r\n").encode())
            if not n_: continue
            answer(d, n_, words); time.sleep(wait_)
            if how == "tray": tray = "item.menu.call_event(5, 'clicked', Variant('i', 0), 0)"; d.ask(tray)
            else: s.p.send_signal(signal.SIGTERM if how == "term" else signal.SIGKILL)
            check(until(lambda: s.p.poll() is not None, 12), f"{how} {wait_}: it ends"); time.sleep(.5); s.p = d.fosta(); until(d.windows, 10); time.sleep(6)
            for tab in [x for x in d.nodes() if f"Re: {subject}" in x[1]][:1]: d.press(tab[1]); time.sleep(1)
            here_ = any(words in str(x[2]) for x in d.nodes()); time.sleep(12); there = arrived(words); d.shot(os.environ["SHOTS"] + f"/ways-right-{k}.png")
            note(f"{how} after {wait_} s, {'secret' if secret else 'plain'}: here {here_}, arrived {there}, on the server {on_disk(words)}")
            if secret: check(not there and not on_disk(words), f"{how} {wait_}: nothing in the clear", (there, on_disk(words)))
            check(len(there) <= 1, "never twice", there)
            if how != "kill" or here_ or there: check(here_ or there, f"{how} {wait_}, {'secret' if secret else 'plain'}: the words are here or have gone", (here_, there))
            else: note("   killed: the words are LOST")
        finally: s.end()
sys.exit(kit.run(os.environ["ONLY"].split() if "ONLY" in os.environ else []))
