"""What goes wrong in life: two programs at once, no network, a sudden end, very much mail."""
from kit import *
from world import *
import world, random

@test("L01", "N04")
def counts_in_a_hurry():
    """A mailbox fetched while an action is on its way must not leave the old numbers standing."""
    a = app[0]
    for i in range(3):
        fresh(f"Hurry {i}")
    for i in range(12):
        a.do('do archive "Hurry *"', f"wait {i * 7}", "cmd undo", f"wait {i * 5 % 60}", "cmd redo", f"wait {i * 11 % 90}", "cmd undo")
    a.quiet()
    counts_agree()
    agree_on(ana, a, "after many quick changes both agree on every letter")

@test("N04", "N05", "C07")
def two_programs():
    a = app[0]
    b = App("two")
    b.do('expect "Welcome to Fosta"')
    sign_in(b, "ana")
    becomes(lambda: b.tell('expect "Open the inbox"')[0], "a second program signs in to the same mailbox", 20)
    b.do("wait 300", 'click "Open the inbox"')
    for i in range(6):
        fresh(f"Shared {i}")
    until(lambda: len([e for e in b.emails() if e["subject"].startswith("Shared")]) == 6)
    t = time.time()
    a.do('do star "Shared 0"')
    becomes(lambda: "star" in b.email("Shared 0")["flags"], "a star set in one shows in the other")
    note(f"after {(time.time() - t) * 1000:.0f} ms")
    b.do('do archive "Shared 1"')
    becomes(lambda: a.email("Shared 1")["where"] == ["archive"], "and back")
    # The same letters at the same moment, different things and opposite things
    r = random.Random(4)
    a.do('do label-new "Both"')
    for i in range(40):
        for p in (a, b):
            p.tell(r.choice([f'do star "Shared {i % 6}"', f'do star "Shared {i % 6}" off', f'do archive "Shared {i % 6}"', f'do move "Shared {i % 6}" ana@example.org/{ana.box(role="inbox")["name"]}', f'do seen "Shared {i % 6}"', f'do seen "Shared {i % 6}" off', "cmd undo", f'do trash "Shared {i % 6}"']))
    a.quiet(); b.quiet()
    time.sleep(13)  # deletions wait for second thoughts
    agree_on(ana, a, "after 80 changes from two sides the first agrees with the server")
    agree_on(ana, b, "and the second")
    a.do('do rule "Shared rule" shared@rule.example ana@example.org/' + ana.box(role="archive")["name"])
    time.sleep(2)
    b.do('do sync "x"')
    b.do("cmd settings", "wait 300", 'click "Rules" tab', "wait 300")
    becomes(lambda: b.tell('expect "Shared rule"')[0], "a rule made in one is known to the other", 10) or b.shot("shared-rule")
    a.do("cmd undo")
    b.quit()

@test("N06", "Q06")
def without_network():
    a = app[0]
    for i in range(4):
        fresh(f"Offline {i}")
    if not ana.box("Work"):
        a.do('do box-new "ana@example.org::Work"')
    a.do('do contact-new "Known Nino" known@example.net')
    a.quiet()
    server("stop")
    becomes(lambda: all(x["state"] in (1, 2, 4) for x in a.model("none")["accounts"]), "the program notices that the server is gone", 20)
    a.do('do star "Offline 0"', 'do archive "Offline 1"', 'do box-new "ana@example.org::Made offline"', 'do move "Offline 2" ana@example.org/Made offline', 'do label-new "Offline label"',
         'do label "Offline 0" Offline label', 'do seen "Offline 3"')
    for i in range(1, 4):
        a.do(f'do send "Post {i}" beka@example.org')
    a.do('do box-rename "ana@example.org/Work" Workshop')
    a.do(f'do event-new "ana@example.org::Offline tea" {int(time.time()) // 3600 * 3600 + 86400} 30', 'do contact-new "Offline Eka" eka@example.net', 'do contact-edit "Known Nino" new words')
    a.do('do send "Taken back" beka@example.org undo 60', "wait 100", 'do unsend "Taken back"')
    a.shot("offline")
    waiting = a.pending()
    check(waiting >= 7, "what was done waits", waiting)
    a.quit()
    a = app[0] = App("one")
    look = lambda s: (a.email(s) or {}).get("where")
    check(look("Offline 1") == ["archive"] and look("Offline 2") == ["Made offline"] and "star" in a.email("Offline 0")["flags"] and a.email("Offline 0")["labels"] == ["Offline label"],
          "after a restart without network everything is as it was left", [look("Offline 1"), look("Offline 2"), a.email("Offline 0")])
    names = [b["name"] for b in a.model("none")["boxes"] if b["account"] == 1]
    check("Workshop" in names and "Work" not in names and "" not in names, "the renamed mailbox has its new name", names)
    check(any(e["title"] == "Offline tea" for e in a.json("calendar")["events"]), "a new event is there")
    people = {p["name"]: p["notes"] for p in a.json("people")}
    check("Offline Eka" in people and people.get("Known Nino") == "new words", "a new contact and a changed one", people)
    check([o["subject"] for o in a.model()["outbox"]] == ["Post 1", "Post 2", "Post 3"], "the letters wait in the outbox", a.model()["outbox"])
    a.do('do send "Post 4" beka@example.org', 'do star "Offline 0" off', 'do star "Offline 0"')
    server("start")
    t = time.time()
    becomes(lambda: a.pending() == 0 and [x["state"] for x in a.model("none")["accounts"]] == [0, 0], "when the server is back, it all goes out by itself", 90)
    note(f"{time.time() - t:.0f} s after the server came back")
    becomes(lambda: len([e for e in beka.emails() if e["subject"].startswith("Post ")]) >= 4, "the letters arrive", 20)
    time.sleep(2)
    got = [e["subject"] for e in beka.emails() if e["subject"].startswith("Post ")]
    check(got == ["Post 1", "Post 2", "Post 3", "Post 4"], "each once and in order", got)
    check(not beka.email("Taken back"), "the one that was taken back does not")
    check([e["subject"] for e in ana.emails() if e["subject"].startswith("Post ")].count("Post 1") == 1 and ana.where("Post 1") == ["sent"], "one copy in sent")
    same(lambda: a.model()["outbox"], [], "the outbox is empty")
    check(ana.where("Offline 1") == ["archive"] and ana.where("Offline 2") == ["Made offline"], "moved letters are there", (ana.where("Offline 1"), ana.where("Offline 2")))
    check(len([b for b in ana.boxes() if b["name"] == "Made offline"]) == 1, "the mailbox was made once")
    check("$flagged" in ana.keywords("Offline 0") and "$seen" in ana.keywords("Offline 3"), "flags, too", ana.keywords("Offline 0"))
    check(ana.box("Workshop") and not ana.box("Work"), "the mailbox is renamed")
    agree_on(ana, a, "both agree on every letter")

@test("N06", "L01", "W10")
def waiting_in_sight():
    """What is sent without a connection stands in Sent, what is sent later in Scheduled, and says so (250)."""
    a = app[0]
    a.quiet()
    server("stop")
    becomes(lambda: all(x["state"] in (1, 2, 4) for x in a.model("none")["accounts"]), "the program notices that the server is gone", 20)
    a.do('do send "Still here" beka@example.org', 'do send "For later" beka@example.org later 90000', "wait 1500", "cmd go-sent", "wait 500", 'expect "To beka@example.org, Still here" listitem')
    a.shot("waiting-sent")
    a.do('do send "Not yet" beka@example.org', "wait 1000", 'click "To beka@example.org, Not yet" listitem', "wait 500")
    a.shot("waiting-open")
    a.do("key delete", 'expect "Not sent yet"', "wait 200", 'rclick "To beka@example.org, Not yet" listitem', "wait 200")
    a.shot("waiting-menu")
    a.do('click "Take back" menuitem', "check writing 1", 'absent "To beka@example.org, Not yet" listitem')
    a.do('click "Scheduled" treeitem', 'expect "To beka@example.org, For later" listitem')
    a.shot("waiting-scheduled")
    a.do('do unsend "For later"', "wait 300", 'absent "Scheduled" treeitem')
    server("start")
    becomes(lambda: beka.email("Still here") is not None, "it goes out when the server is back", 60)
    a.do("cmd go-sent", "wait 1500", 'expect "To beka@example.org, Still here" listitem')
    check(beka.email("Not yet") is None, "the one taken back does not")
    a.shot("waiting-gone")

@test("N06", "W09")
def answered_without_a_connection():
    """As Ines did it (250): she answers while the server is away, looks for her letter everywhere, changes it, and it goes once."""
    a = app[0]
    deliver("ana", "Dinner on Friday", "Shall we eat together on Friday?\n", frm="Beka <beka@example.org>")
    until(lambda: a.email("Dinner on Friday"))
    a.quiet()
    server("stop")
    becomes(lambda: all(x["state"] in (1, 2, 4) for x in a.model("none")["accounts"]), "the program notices that the server is gone", 20)
    a.do("cmd go-inbox", 'click "Beka, Dinner on Friday" listitem', "wait 800", "key r", "wait 600", "type Gladly, at seven.", "wait 300", "key ctrl+enter", 'expect "Will be sent when you are online"')
    a.shot("ines-1-sent")
    a.do("wait 13000", 'expect "Take back" button')
    a.shot("ines-2-conversation")
    a.do("cmd go-sent", "wait 500", 'expect "To Beka, Dinner on Friday" listitem')
    a.shot("ines-3-in-sent")
    a.do("cmd go-all", "wait 500")
    a.shot("ines-4-all-mail")
    a.quit()
    a = app[0] = App("one")  # she looks again the next morning
    before = int(a.tell("check writing 0")[0] is False)  # "Not yet" of the test before was open when the program ended, and is open again
    a.do("wait 1500", "cmd go-sent", "wait 500", 'click "To Beka, Dinner on Friday" listitem', "wait 800", 'click "Take back" button', "wait 600", f"check writing {before + 1}")
    a.shot("ines-5-taken-back")
    a.do('absent "To Beka, Dinner on Friday" listitem', "type At eight, rather. ", "wait 300", "key ctrl+enter", "wait 800", f"check writing {before}", 'expect "To Beka, Dinner on Friday" listitem')
    server("start")
    becomes(lambda: beka.email("Re: Dinner on Friday") is not None, "it goes out when the server is back", 60)
    time.sleep(3)
    got = beka.emails("Re: Dinner on Friday", full=True)
    text = " ".join(v["value"] for v in got[0]["bodyValues"].values())
    check(len([e for e in got if "$draft" not in e["keywords"]]) == 1 and "At eight, rather." in text and "Gladly, at seven." in text, "once, with what she changed", (len(got), text))
    same(lambda: ana.where("Re: Dinner on Friday"), ["sent"], "and it lies in her Sent")
    check(len(ana.emails("Re: Dinner on Friday")) == 1, "one of it", len(ana.emails("Re: Dinner on Friday")))
    a.do("wait 1500", 'expect "To Beka, Dinner on Friday" listitem', 'click "To Beka, Dinner on Friday" listitem', "wait 900", 'absent "Take back" button')
    a.shot("ines-6-gone-out")

@test("N06", "N08")
def sudden_end():
    """kill -9 in the middle of many actions, again and again."""
    r = random.Random(8)
    a = app[0]
    for i in range(20):
        deliver("ana", f"Crash {i}")
    until(lambda: len([e for e in a.emails(account="ana") if e["subject"].startswith("Crash")]) == 20)
    a.do('do archive "Crash 0"', "cmd undo")
    until(lambda: ana.box(role="archive"))
    want, sent = {f"Crash {i}": (["inbox"], False) for i in range(20)}, []
    inbox, archive = ana.box(role="inbox")["name"], ana.box(role="archive")["name"]
    times = []
    for round_ in range(6):
        for k in range(r.randrange(5, 45)):
            s = f"Crash {r.randrange(20)}"
            where, star = want[s]
            what = r.randrange(4)
            if what == 0:
                a.do(f'do star "{s}"' + (" off" if star else "")); want[s] = (where, not star)
            elif what == 1:
                go = "archive" if where == ["inbox"] else "inbox"
                a.do(f'do move "{s}" ana@example.org/{archive if go == "archive" else inbox}'); want[s] = ([go], star)
            elif what == 2 and len(sent) < 25:
                sent.append(f"Survivor {len(sent)}"); a.do(f'do send "{sent[-1]}" beka@example.org')
            else:
                time.sleep(r.random() * 0.02)
        a.kill()
        t = time.time()
        a = app[0] = App("one")
        times.append(time.time() - t)
    becomes(lambda: a.pending() == 0 and [x["state"] for x in a.model("none")["accounts"]] == [0, 0], "after six sudden ends all is sent", 60)
    # What was on the wire when it was killed nobody can know about: it asks, and sends nothing a second time by itself. One letter for each end, no more
    doubts = [x for x in a.model("none")["outbox"] if x["state"] == 2]
    check(len(doubts) <= 6 and all(x["error"].startswith("The connection broke while this letter was being sent") for x in doubts), "in doubt is at most the one that was being sent, for each end", doubts); note(f"in doubt after six ends: {[x['subject'] for x in doubts]}")
    for x in doubts: a.do(f"let-be {x['subject']}" if beka.email(x["subject"]) else f'do outbox-retry "{x["subject"]}"')
    becomes(lambda: not a.model("none")["outbox"], "decided, they are gone from the outbox", 60)
    now = lambda: {e["subject"]: (e["where"], "star" in e["flags"]) for e in a.emails(account="ana") if e["subject"].startswith("Crash")}
    until(lambda: now() == want, 10)
    check(now() == want, "nothing that was done is lost here", {k: (now().get(k), want[k]) for k in want if now().get(k) != want[k]})
    agree_on(ana, a, "nor on the server")
    until(lambda: len([e for e in beka.emails() if e["subject"].startswith("Survivor")]) >= len(sent), 20)
    time.sleep(2)
    got = sorted((e["subject"] for e in beka.emails() if e["subject"].startswith("Survivor")), key=lambda s: int(s.split()[1]))
    check(got == sent, f"{len(sent)} letters, each exactly once", {"twice": [s for s in set(got) if got.count(s) > 1], "lost": [s for s in sent if s not in got]})
    copies = [e["subject"] for e in ana.emails() if e["subject"].startswith("Survivor")]
    check(sorted(copies) == sorted(sent), "one copy each in sent", {"twice": [s for s in set(copies) if copies.count(s) > 1], "lost": [s for s in sent if s not in copies]})
    note(f"starting again took {max(times) * 1000:.0f} ms at most")

@test("W10")
def sent_without_us():
    a = app[0]
    a.do('do send "While we are gone" beka@example.org later 140')
    a.quiet(4)
    time.sleep(1.5)
    a.quit()
    became = until(lambda: beka.email("While we are gone"), 170)
    check(became, "a letter scheduled on the server goes out while the program is not running")
    a = app[0] = App("one")
    t = time.time()
    same(lambda: a.model()["outbox"], [], "afterwards the program knows that it is sent", 40)
    note(f"after {time.time() - t:.0f} s")
    same(lambda: ana.where("While we are gone"), ["sent"], "it lies in sent", 15)
    check(len(beka.emails("While we are gone")) == 1, "once")

@test("W09", "W10")
def quit_while_sending():
    """Ends the program in the seconds in which a letter could still be taken back."""
    a = app[0]
    a.do('do send "Last words" beka@example.org undo 8')
    a.quit()
    becomes(lambda: beka.email("Last words"), "a letter is sent when the program ends, not forgotten", 15)
    time.sleep(45)
    a = app[0] = App("one")
    same(lambda: a.model()["outbox"], [], "and does not stand in the outbox for ever", 60)
    check(len(beka.emails("Last words")) == 1, "it went once")

@test("Q06", "L03", "S02", "N08", "Q02")
def very_much_mail():
    count = int(os.environ.get("MAILS", "20000"))
    t = time.time()
    subprocess.run([sys.executable, TOP + "/tests/stalwart/fill.py", URL, "big", str(count)], check=True)
    note(f"{count} letters put on the server in {time.time() - t:.0f} s")
    big = Server("big")
    b = App("big")
    b.do('expect "Welcome to Fosta"')
    sign_in(b, "big")
    t = time.time()
    until(lambda: b.model("none")["accounts"], 20)
    becomes(lambda: int(b.tell("count")[1].split()[0]) >= 50, "the newest letters are there", 20)
    note(f"first letters after {time.time() - t:.1f} s")
    b.do('click "Open the inbox"')
    # Far back, before it has been fetched: only the server can know
    early = int(b.tell("count")[1].split()[0])
    subject = "Letter number 7 about Kapanadze"
    b.json('ids subject:"Letter number 7 about"')
    got = until(lambda: subject in b.json('ids subject:"Letter number 7 about"')["subjects"], 20)
    check(got, f"a letter from the far end is found by the server while {early} are here")
    becomes(lambda: b.model("none")["accounts"][0]["sync"] >= 1, "the first sync ends", 240)
    note(f"all of it after {time.time() - t:.0f} s: {b.tell('count')[1].split()[0]} letters here")
    same(lambda: int(b.tell("count")[1].split()[0]), count, "all letters are here", 60)
    with open(f"/proc/{b.p.pid}/status") as f:
        mem = {l.split(":")[0]: int(l.split()[1]) // 1024 for l in f if l.startswith(("RssAnon", "VmHWM"))}
    note(f"private memory with {count} letters: {mem}")
    n = big.ask("Email/query", filter={"from": "nino"}, calculateTotal=True, limit=1)["total"]
    same(lambda: b.json("ids from:nino")["n"], n, "a search finds as many as the server's own", 20)
    inbox = big.box(role="inbox")["name"]
    t = time.time()
    b.do(f'do box-read "big@example.org/{inbox}"')
    note(f"marking all as read took {(time.time() - t) * 1000:.0f} ms here")
    same(lambda: big.box(role="inbox")["unreadEmails"], 0, "all are read on the server", 60)
    note(f"and {time.time() - t:.1f} s until the server had it")
    b.do("cmd undo")
    same(lambda: big.box(role="inbox")["unreadEmails"], count // 5, "undo brings them back", 60)
    b.quiet(60)
    b.do("cmd go-inbox", "wait 300")
    b.shot("big")
    ok, cpu = b.tell("cpu 3000")
    note("at rest: " + cpu)
    b.quit()
    t = time.time()
    b = App("big")
    b.do("wait 50")
    note(f"starting with {count} letters: {time.time() - t:.2f} s until it answers; " + " ".join(l for l in b.tail(4000).splitlines() if "after" in l)[-400:])
    same(lambda: int(b.tell("count")[1].split()[0]), count, "all are there again", 20)
    kept = [int(n) for n in re.findall(r"sync: \S+: (\d+) letters from the disk", b.tail(200000))]
    check(kept[-1:] == [count], "all from the cache", kept)
    deliver("big", "One more")
    t = time.time()
    becomes(lambda: b.email("One more"), "and a new one arrives", 15)
    b.quit()

@test("W10")
def held_by_the_server():
    a = app[0]
    a.do('do send "Held" beka@example.org later 140')
    a.quiet(4)
    time.sleep(1)
    q = ana.ask("EmailSubmission/query")
    note("submissions: " + json.dumps(q)[:300])
    g = ana.ask("EmailSubmission/get", ids=q["ids"])["list"]
    note("they say: " + json.dumps(g)[:900])
    check(ana.where("Held") == ["scheduled"], "it lies among the scheduled letters on the server", ana.where("Held"))
    becomes(lambda: beka.email("Held"), "it goes at its time", 170)
    for _ in range(5):
        time.sleep(1)
    note("afterwards: " + json.dumps(ana.ask("EmailSubmission/get", ids=q["ids"]))[:900])
    same(lambda: a.model()["outbox"], [], "the outbox is empty again", 40)
    same(lambda: ana.where("Held"), ["sent"], "it lies in sent")
