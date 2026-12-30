from kit import *
from world import *
import world

@test("A01", "A02", "A03", "A09", "N01", "N03")
def two_accounts():
    deliver("ana", "Already there")
    deliver("beka", "Beka's first")
    until(lambda: ana.email("Already there") and beka.email("Beka's first"))
    a = world.app[0] = App("one")
    a.do('expect "Welcome to Fosta"')
    sign_in(a, "ana", "not the password")
    becomes(lambda: a.tell('expect "Password"')[0], "a wrong password brings back the field", 15)
    check(a.model()["accounts"] == [], "and makes no account")
    a.shot("wrong-password")
    a.do("key ctrl+a", "type ana-secret", "key enter")
    agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20) or a.shot("ana-not-in")
    a.do("wait 300", 'click "Open the inbox"', "wait 300")
    becomes(lambda: a.email("Already there", "ana"), "the first sync brings what was there")
    a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300")
    a.shot("accounts")
    a.do('click "Add an account" button', "wait 400")
    sign_in(a, "beka")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 20) or a.shot("beka-not-in")
    a.do("wait 300", 'click "Open the inbox"', "wait 300")
    becomes(lambda: a.email("Beka's first", "beka"), "the second account's mail is here")
    a.tell("key esc")
    m = a.model()
    check([x["state"] for x in m["accounts"]] == [0, 0], "both are connected", m["accounts"])
    same(lambda: [x["sync"] for x in a.model()["accounts"]], [1, 1], "the first sync is done")
    a.do("cmd go-inbox", "wait 300")
    a.shot("both")

@test("A08")
def quota():
    q = until(lambda: [x["total"] for x in app[0].model()["accounts"]] == [2000000000, 2000000000])
    check(q, "the quota is the server's", app[0].model()["accounts"][0]["total"])
    check(app[0].model()["accounts"][0]["used"] > 0, "something is used")

@test("L01")
def mailboxes_match():
    for s in (ana, beka):
        m = app[0].model()
        acc = next(a["id"] for a in m["accounts"] if a["email"].startswith(s.user))
        mine = {b["jid"]: (b["name"], b["total"], b["unread"]) for b in m["boxes"] if b["account"] == acc and not b["jid"].startswith("#")}
        check(mine == {b["id"]: (b["name"], b["totalEmails"], b["unreadEmails"]) for b in s.boxes()}, f"mailboxes and counts of {s.user} are the server's", mine)

@test("N05", "P14")
def push():
    delays = []
    for i in range(12):
        subject = f"Pushed {i}"
        t = time.time()
        deliver("ana" if i % 2 else "beka", subject)
        # The clock starts when the server has the letter, which is before curl returns
        while not app[0].email(subject) and time.time() - t < 10:
            time.sleep(0.005)
        delays.append(time.time() - t)
        time.sleep(0.15 if i % 3 else 0.8)
    check(max(delays) < 3, "new mail arrives by itself", delays)
    note(f"from handing in to the list: {min(delays) * 1000:.0f} ms at best, {sorted(delays)[len(delays) // 2] * 1000:.0f} ms in the middle, {max(delays) * 1000:.0f} ms at worst")

@test("L01", "N04")
def counts_follow():
    for i in range(3):
        fresh(f"Count {i}")
    counts_agree()
    ana.ask("Email/set", update={ana.email("Count 1")["id"]: {"keywords/$seen": True}})
    counts_agree()
