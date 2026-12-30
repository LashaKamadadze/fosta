"""What all tests share: the servers' view of ana and beka, and the program that has both accounts."""
from kit import *
ana, beka = Server("ana"), Server("beka")
app = [None]
def end():
    if app[0] and app[0].p.poll() is None:
        app[0].quit()
def fresh(subject, to="ana", **more):
    """A new letter from outside, seen by the program."""
    deliver(to, subject, **more)
    if not until(lambda: app[0].email(subject, to), 10):
        check(False, f"the letter \"{subject}\" arrives")
    return subject

def counts_agree(s=ana, a=None):
    """Mailboxes, their totals and unread numbers are the server's."""
    a = a or app[0]
    def here():
        m = a.model("no such subject")
        acc = next(x["id"] for x in m["accounts"] if x["email"].startswith(s.user))
        return {b["name"]: (b["total"], b["unread"]) for b in m["boxes"] if b["account"] == acc and not b["jid"].startswith("#")}
    want = [None]
    def right():
        want[0] = {b["name"]: (b["totalEmails"], b["unreadEmails"]) for b in s.boxes()}
        return here() == want[0]
    ok = until(right, 6)
    now = here()
    check(ok, f"all counts of {s.user} agree", {k: (now.get(k), want[0].get(k)) for k in {*now, *want[0]} if now.get(k) != want[0].get(k)})
def restart(wait=True):
    """Ends the program as a person would, and starts it again."""
    app[0].quit()
    app[0] = App("one")
    if wait:
        until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 15)
    return app[0]

def agree_on(s, a, what, seconds=10):
    """Every letter: the same mailboxes, flags and labels here and on the server."""
    def differences():
        boxes = {b["id"]: b["role"] or b["name"] for b in s.boxes()}
        there = {e["id"]: (sorted(boxes.get(b, "?") for b in e["mailboxIds"]), "$seen" in e["keywords"], "$flagged" in e["keywords"], "$pinned" in e["keywords"]) for e in s.emails()}
        here = {e["jid"]: (e["where"], "seen" in e["flags"], "star" in e["flags"], "pinned" in e["flags"]) for e in a.emails(account=s.user)}
        names = {e["id"]: e["subject"] for e in s.emails()}
        return {names.get(k, k): (here.get(k), there.get(k)) for k in {*here, *there} if here.get(k) != there.get(k)}
    until(lambda: not differences(), seconds)
    d = differences()
    return check(not d, what, d)
