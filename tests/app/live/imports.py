"""Files of letters against a real server: the line breaks, the program is killed or quits in the middle, the same file comes again, marks and
dates, and everything out again while the first sync still goes on (733 to 750).  RUN=imports.py tests/app/withdraw.sh"""
import subprocess, sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs in

def mbox(name, n, size=0, marks=""):
    path = f"{DIR}/{name}.mbox"
    with open(path, "w") as f:
        for i in range(n):
            f.write(f"From x@y.example Thu Jan  1 00:00:00 2015\nFrom: P <p@y.example>\nTo: ana@example.org\nDate: Thu, 01 Jan 2015 00:{i // 60 % 60:02d}:{i % 60:02d} +0000\n"
                    f"Subject: {name} {i}\n{marks}Message-ID: <{name}{i}@y.example>\n\nwords {i}\n" + ("x" * 70 + "\n") * (size // 71) + "\n")
    return path
def all_of(name, s=ana):  # past any limit of the server
    ids, at = [], 0
    while True:
        more = s.ask("Email/query", filter={"from": "p@y.example"}, sort=[{"property": "receivedAt", "isAscending": True}], position=at, limit=500)["ids"]
        ids += more; at += len(more)
        if not more: break
    out = []
    for i in range(0, len(ids), 400): out += s.ask("Email/get", ids=ids[i:i + 400], properties=["id", "subject", "keywords", "receivedAt", "blobId", "messageId"])["list"]
    return [e for e in {e["id"]: e for e in out}.values() if e["subject"].startswith(name + " ")]
def count(name): e = all_of(name); return len(e), len({x["subject"] for x in e})
def begun(than=60): # a cheap question: to count the letters themselves takes longer than a fast machine needs for all of them
    at = sum(b["totalEmails"] for b in ana.ask("Mailbox/get", ids=None)["list"]); return lambda: sum(b["totalEmails"] for b in ana.ask("Mailbox/get", ids=None)["list"]) > at + than
def drop(path): app[0].do("key esc", "cmd go-inbox", "wait 300", f"drop 420 700 {path}")
def says(t): return app[0].tell(f'expect "{t}"')[0]
def all_there(name, n, seconds):
    t = time.time(); same(lambda: count(name), (n, n), f"all {n} of {name} are there, each once", seconds); note(f"{name}: {count(name)} after {time.time() - t:.0f} s")
def online(): return until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 60)

@test("733")
def the_line_breaks():
    a = app[0]; some = begun(); drop(mbox("Line", 2000, 20000)); check(says("Importing 2000 letters into Inbox"), "it says how many")
    until(some, 30, .02); server("stop"); a.do("wait 6000"); server("start"); n = count("Line")[0]; note(f"the server was away for 6 s; {n} were there before"); check(n < 2000, "in the middle of it", n)
    all_there("Line", 2000, 240); a.do("wait 1500"); check(not [x for x in a.model("none")["accounts"] if "import" in (x.get("error") or "")], "nothing is said to be wrong with it", a.model("none")["accounts"]); online()

@test("734")
def twice():
    a = app[0]; f = mbox("Twice", 20); drop(f); all_there("Twice", 20, 40); a.do("wait 1500"); drop(f); a.do("wait 1000")
    check(says("There were no new letters. 20 were there already."), "the second time it says that they are there"); a.shot("imports-twice"); time.sleep(3); all_there("Twice", 20, 5)

@test("734")
def killed_in_the_middle():
    a = app[0]; f = mbox("Killed", 3000, 20000); some = begun(); drop(f); until(some, 30, .02); a.kill(); time.sleep(1); n = count("Killed"); note(f"killed when {n} were there"); check(0 < n[0] < 3000, "in the middle of it", n)
    app[0] = App("one"); online(); drop(f); all_there("Killed", 3000, 240)  # at once: the first of them may not even be known here yet

@test("744", "742", "743")
def marks_and_dates():
    a = app[0]; f = f"{DIR}/marks.mbox"
    open(f, "w").write("From p@y.example Thu Jan  1 00:00:00 2015\nStatus: O\nX-Status: F\nFrom: P <p@y.example>\nSubject: Marks unread\nMessage-ID: <mu@y.example>\n\nHello,\n\nFrom Tuesday on: away\n\nDate: Mon, 3 Feb 2020 10:00:00 +0000\n"
        "From p@y.example Fri Jan  2 00:00:00 2015\nX-Mozilla-Status: 0003\nFrom: P <p@y.example>\nDate: Fri, 02 Jan 2015 00:00:00 +0000\nSubject: Marks answered\nMessage-ID: <ma@y.example>\n\nwords\n\n"
        "From - Fri Jan  2 00:00:00 2015\nX-Mozilla-Status: 0009\nFrom: P <p@y.example>\nSubject: Marks deleted\nMessage-ID: <md@y.example>\n\nwords\n\n")
    drop(f); becomes(lambda: len(all_of("Marks")) == 2, "two of the three come", 30); a.do("wait 500"); check(says("Imported 2 letters into Inbox. 1 that was deleted in Thunderbird was left out."), "and it says why"); a.shot("imports-marks")
    is_ = {e["subject"]: (e["receivedAt"], sorted(k for k in e["keywords"] if not k.startswith("$has"))) for e in all_of("Marks")}
    check(is_ == {"Marks unread": ("2015-01-01T00:00:00Z", ["$flagged"]), "Marks answered": ("2015-01-02T00:00:00Z", ["$answered", "$seen"])}, "read, starred, answered and the time are those of the file", is_)

@test("744", "750")
def out_and_in():
    a = app[0]; was = {e["subject"]: ana.blob(e["blobId"]) for e in all_of("Marks")}; out = f"{DIR}/out.mbox"
    until(lambda: len([e for e in a.emails(account="ana") if e["subject"].startswith("Marks ")]) == 2, 20); a.do(f'do export "Marks *" {out}'); becomes(lambda: os.path.exists(out), "it is written", 20)
    ana.ask("Email/set", destroy=[e["id"] for e in all_of("Marks")]); until(lambda: not [e for e in a.emails(account="ana") if e["subject"].startswith("Marks ")], 30)
    drop(out); becomes(lambda: len(all_of("Marks")) == 2, "they come in again", 30); now = {e["subject"]: ana.blob(e["blobId"]) for e in all_of("Marks")}
    check(now == was, "to the byte the same", (was, now)); check({e["subject"]: ("$seen" in e["keywords"], "$flagged" in e["keywords"], "$answered" in e["keywords"]) for e in all_of("Marks")} == {"Marks unread": (False, True, False), "Marks answered": (True, False, True)}, "with their marks", all_of("Marks"))

@test("749")
def memory():
    a = app[0]; f = mbox("Big", 3000, 50000); size = os.path.getsize(f) >> 20
    rss = lambda: int(re.search(r"RssAnon:\s+(\d+)", open(f"/proc/{a.p.pid}/status").read())[1]) // 1024
    before = top = rss(); drop(f); t = time.time()
    while time.time() - t < 12: top = max(top, rss()); time.sleep(.1)
    note(f"a file of {size} MB: {before} MB of memory before, {top} MB at most"); check(top - before < 80 * SLOW, "it is not laid into memory whole", (before, top))
    a.do("key ctrl+z", "wait 1000"); time.sleep(3); n = count("Big"); time.sleep(4); check(count("Big") == n, "taken back it stops", (n, count("Big")))

@test("746")
def everything_out():
    a = app[0]; want = sum(b["totalEmails"] for s in (ana, beka) for b in s.boxes()); out = f"{DIR}/all"; os.makedirs(out); a.quit()
    import shutil; shutil.rmtree(a.home + "/cache", ignore_errors=True)
    for f in os.listdir(a.home + "/data/fosta"):
        if f.startswith("mail-"): os.unlink(a.home + "/data/fosta/" + f)  # the copy of the mail is gone: a first sync
    a = app[0] = App("one"); until(lambda: a.email("Already there", "ana"), 40); here = len(a.emails()); a.do(f'do export-all "{out}"'); note(f"{here} of {want} letters were here when it began")
    until(lambda: a.tell('expect "Exported "')[0], 240, .2); a.shot("imports-all"); n = sum(len(re.findall(rb"(?m)^From \S+ .*\r?\nX-Mozilla-Status: ", open(f"{out}/{f}", "rb").read())) for f in os.listdir(out) if f.endswith(".mbox"))
    if here == want: note("all were here already when it began: too quick to be cut short this time")
    check(n == want, "every letter is in the files", (n, want)); check(a.tell(f'expect "Exported {want} letters"')[0], "and that number is said")

def uploads(files, size):  # what the server takes in an hour: 1000 and 50 MB when nothing is said
    if os.environ.get("STALWART_IS") == "1": subprocess.run([sys.executable, TOP + "/tests/stalwart/one.py", "uploads", URL, str(files), str(size)], check=True); return
    values = [["jmap.protocol.upload.quota.files", str(files)], ["jmap.protocol.upload.quota.size", str(size)]]
    for path, body in (("settings", [{"type": "insert", "prefix": None, "values": values, "assert_empty": False}]), ("reload", None)):
        subprocess.run(["curl", "-sf", "-o", "/dev/null", "-u", "admin:admin-secret", "-H", "Content-Type: application/json"] + (["-d", json.dumps(body)] if body else []) + [f"{URL}/api/{path}"], check=True)
MANY = 10 ** 9
@test("733")
def more_than_an_hour_takes():  # the last: nothing goes up after it for a while
    a = app[0]; uploads(30, MANY); drop(mbox("Hour", 60)); becomes(lambda: any("The server takes only so many letters in an hour." in (x.get("error") or "") for x in a.model("none")["accounts"]), "it says that the rest has to wait", 40); a.do("wait 500"); a.shot("imports-hour")
    n = count("Hour")[0]; check(0 <= n < 60 and a.pending() == 0 and not says("could not be imported"), "none is called refused", (n, a.pending())); note(f"{n} of 60 went up at once")

uploads(MANY, MANY)
names = sys.argv[1:]
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts" or (t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names)))]
sys.exit(kit.run([]))
