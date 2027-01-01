"""Large data and a real server: an address book, a calendar and a mailbox of many letters. Everything arrives, once, and is taken back; and
how long the window stood still while it went on is written down ("stuck": the longest step and the processor time of the dearest one).
RUN=large.py tests/app/withdraw.sh [part of a test's name ...]      PEOPLE=20000 DAYS=2000 LETTERS=20000"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import kit, world
from kit import *
from world import *
import t1_start  # signs in
PEOPLE, DAYS, LETTERS = (int(os.environ.get(k, n)) for k, n in (("PEOPLE", 2000), ("DAYS", 500), ("LETTERS", 3000)))

def many(kind): return ana.ask(kind + "/query", limit=1, calculateTotal=True).get("total")
def ids(kind):
    out = []
    while True:
        got = ana.ask(kind + "/query", position=len(out), limit=5000)["ids"]
        if not got: return out
        out += got
def step(what, *commands, until_=None, seconds=60):
    """Does it, waits until it is so, and says how long the window stood still meanwhile"""
    a = app[0]; a.tell("stuck"); at = time.time()
    if commands: a.do(*commands)
    ok = until(until_, seconds, .2) if until_ else True
    took = time.time() - at; a.do("wait 300")
    wall, work = a.tell("stuck")[1].split()
    note(f"{what:<46} {took:7.1f} s   stuck {wall:>7} ms, its cpu {work:>7} ms")
    return check(ok, what)
def rest(seconds): return lambda: app[0].pending() == 0
def nobody(before):
    """None of them is on the server any more; else who, whether they stand here too, and what was said"""
    now = ids("ContactCard"); left = [i for i in now if i not in before]
    names = [c.get("name", {}).get("full") for c in ana.ask("ContactCard/get", ids=left[:20])["list"]] if left else []
    here = [p["name"] for p in app[0].json("people") if p["name"] in names] if left else []
    check(set(now) == before, "nobody of them is on the server", (len(before), len(now), names, "here: %d" % len(here), [x.get("error") for x in app[0].model("none")["accounts"]]) if left else len(now))

@test("quick")
def people():
    a = app[0]; before = set(ids("ContactCard"))
    with open(DIR + "/book.vcf", "w") as f:
        for i in range(PEOPLE): f.write(f"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Reader {i}\r\nEMAIL:p{i}@perf.example\r\nEMAIL;TYPE=HOME:q{i}@home.example\r\nTEL;TYPE=CELL:+995 555 {i:06}\r\nORG:House {i % 400}\r\nNOTE:met at noon\r\nEND:VCARD\r\n")
    a.do("cmd go-contacts", "wait 500")
    step(f"{PEOPLE} people are here", f"drop 420 700 {DIR}/book.vcf", until_=lambda: a.tell(f'expect "Imported {PEOPLE} contacts" alert')[0])
    step("  and on the server", until_=rest(0), seconds=600)
    now = ids("ContactCard")
    check(len(now) == len(set(now)) == len(before) + PEOPLE, "everybody once", (len(before), len(now)))
    step("  taken back", "key ctrl+z", until_=lambda: not any(p["name"].startswith("Reader ") for p in a.json("people")))
    step("  and on the server", until_=rest(0), seconds=600)
    check(set(ids("ContactCard")) == before, "those from before are left", len(ids("ContactCard")))
    # Taken back while most of them are still on their way: whoever is on the server by then goes from it, and nobody comes later
    step("  brought in again", f"drop 420 700 {DIR}/book.vcf", until_=lambda: a.tell(f'expect "Imported {PEOPLE} contacts" alert')[0])
    until(lambda: len(ids("ContactCard")) > len(before), 60, .1); note(f"on their way still: {a.pending()}")
    step("  taken back meanwhile", "key ctrl+z", until_=rest(0), seconds=600)
    nobody(before)
    if PEOPLE >= 10000: # enough time to press Stop
        with open(DIR + "/very.vcf", "w") as f: # so many that there is time to press Stop
            for i in range(150000): f.write(f"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Reader {i}\r\nEMAIL:p{i}@perf.example\r\nEND:VCARD\r\n")
        a.tell("stuck"); a.do(f"drop 420 700 {DIR}/very.vcf"); there = until(lambda: a.tell('click "Stop" button')[0], 20, .01) # it shows for less than a second
        check(there and until(lambda: a.tell('expect "Stopped. Nothing was changed." alert')[0], 60, .1), "stopped in the middle, and it is said"); a.shot("large-stopped")
        note(f"  while it was stopped: stuck {a.tell('stuck')[1]} ms"); step("  and at rest", until_=rest(0), seconds=600)
        nobody(before)
    # In and out and in again, without waiting for the server: the orders of one round stand behind those of the one before
    a.do("wait 5500"); told = lambda: a.tell(f'expect "Imported {PEOPLE} contacts" alert')[0]
    a.do(f"drop 420 700 {DIR}/book.vcf"); until(told, 60, .1); until(lambda: a.pending() == 0, 900)
    a.do("key ctrl+z", "wait 1500", f"drop 420 700 {DIR}/book.vcf"); check(until(told, 60, .1), "brought in while they still go", [x.get("error") for x in a.model("none")["accounts"]])
    note(f"on their way: {a.pending()}"); step("  taken back at once", "key ctrl+z", until_=rest(0), seconds=1200); nobody(before)
    # Killed in the middle of it: the next start says how many of how many came, and brings the rest, or takes them back
    with open(DIR + "/four.vcf", "w") as f:
        for i in range(4 * PEOPLE): f.write(f"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Reader {i}\r\nEMAIL:p{i}@perf.example\r\nEND:VCARD\r\n")
    for way in ("Import the rest", "Delete them"):
        a.do("wait 5500"); a.tell("count"); had = lambda: sum(p["name"].startswith("Reader ") for p in a.json("people"))
        a.do(f"drop 420 700 {DIR}/four.vcf"); until(lambda: had() > 0, 60, .01); a.kill()
        world.app[0] = a = App("one"); check(until(lambda: a.tell('expect "The import is not finished" heading')[0], 60, .1), "it is asked what becomes of it"); a.shot("large-cut-" + way.split()[0].lower())
        came = had(); check(0 < came < 4 * PEOPLE and a.tell(f'expect "Fosta closed while contacts were being imported from “four.vcf”. {came} of {4 * PEOPLE} are here."')[0], "and how many there are", came)
        a.do(f'click "{way}" button')
        if way == "Import the rest": check(until(lambda: had() == 4 * PEOPLE, 120, .5), "then all of them are here, and nobody twice", had())
        else: check(until(lambda: had() == 0, 120, .5), "then none of them is here", had())
        step(f"  {way.lower()}: at the server as well", until_=rest(0), seconds=1800)
        now = ids("ContactCard"); check(len(now) - len(before) == (4 * PEOPLE if way == "Import the rest" else 0), "as many at the server", (len(before), len(now)))
        gone = [i for i in now if i not in before]
        for i in range(0, len(gone), 400): ana.ask("ContactCard/set", destroy=gone[i:i + 400])
        until(lambda: had() == 0, 60, .5); a.do("cmd go-contacts", "wait 300")
    # Ended and started again while most of them are still on their way: they are shown a little at a time, and everybody arrives once
    a.do("wait 5500"); step("  brought in again", f"drop 420 700 {DIR}/book.vcf", until_=lambda: a.tell(f'expect "Imported {PEOPLE} contacts" alert')[0])
    until(lambda: len(ids("ContactCard")) > len(before), 60, .1); world.restart(); a = app[0]; note(f"started again, on their way still: {a.pending()}; stuck until here: {a.tell('stuck')[1]} ms")
    step("  after a restart", until_=lambda: a.pending() == 0, seconds=600)
    now = ids("ContactCard"); check(len(now) == len(set(now)) == len(before) + PEOPLE, "everybody once", (len(before), len(now)))
    check(sum(p["name"].startswith("Reader ") for p in a.json("people")) == PEOPLE, "and here as well")
    gone = [i for i in now if i not in before]
    for i in range(0, len(gone), 400): ana.ask("ContactCard/set", destroy=gone[i:i + 400])
    step("  all of them deleted by another computer", until_=lambda: set(ids("ContactCard")) == before and a.pending() == 0, seconds=120); a.do("wait 1500")
    a.do("cmd go-inbox")

@test("quick")
def days():
    a = app[0]; before = set(ids("CalendarEvent"))
    with open(DIR + "/days.ics", "w") as f:
        f.write("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//perf//EN\r\n")
        for i in range(DAYS):
            t = int(time.time()) // 3600 * 3600 + (i - DAYS // 2) * 7200
            f.write("BEGIN:VEVENT\r\nUID:perf-%d@perf.example\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:Kiln %d\r\nEND:VEVENT\r\n" % (i, *(time.strftime("%Y%m%dT%H%M%SZ", time.gmtime(x)) for x in (t, t + 3600)), i))
        f.write("END:VCALENDAR\r\n")
    a.do("cmd go-calendar", "wait 500")
    step(f"{DAYS} events are here", f"drop 700 700 {DIR}/days.ics", until_=lambda: a.tell(f'expect "Imported {DAYS} events" alert')[0])
    step("  and on the server", until_=rest(0), seconds=600)
    check(len(set(ids("CalendarEvent")) - before) == DAYS, "every event once", len(ids("CalendarEvent")))
    step("  taken back", "key ctrl+z", until_=rest(0), seconds=600)
    check(set(ids("CalendarEvent")) == before, "those from before are left", len(ids("CalendarEvent")))
    a.do("cmd go-inbox")

@test("quick")
def letters():
    a = app[0]; was = many("Email")
    a.tell("stuck"); at = time.time()
    subprocess.run([sys.executable, "-B", TOP + "/tests/stalwart/fill.py", URL, "ana", str(LETTERS)], check=True, stdout=subprocess.DEVNULL)
    here = lambda: sum(b["total"] for b in a.model("no such subject")["boxes"] if b["role"] == 1 and b["account"] == a.model("no such subject")["accounts"][0]["id"])
    all_ = until(lambda: int(a.tell("count")[1].split()[0]) >= LETTERS, 300, 1)
    a.do("wait 1500"); wall, work = a.tell("stuck")[1].split()
    note(f"{LETTERS} letters came in: {time.time() - at:.1f} s, stuck {wall} ms, its cpu {work} ms"); check(all_, "they are all here")
    a.do("click 100 180", "wait 500")  # the inbox of ana
    inbox = ana.box(role="inbox")["id"]
    starred = lambda: ana.ask("Email/query", filter={"hasKeyword": "$flagged", "inMailbox": inbox}, limit=1, calculateTotal=True)["total"]
    lying = lambda: ana.ask("Email/query", filter={"inMailbox": inbox}, limit=1, calculateTotal=True)["total"]
    n = lying()
    step("  all chosen", "cmd select-all"); check(a.tell(f"check selected {n}")[0], "all of them are")
    step("  starred", "cmd star"); step("  and on the server", until_=lambda: a.pending() == 0 and starred() == n, seconds=600)
    step("  taken back", "cmd undo"); step("  and on the server", until_=lambda: a.pending() == 0 and starred() == 0, seconds=600)
    a.do("cmd select-all"); step("  put into the archive", "cmd archive"); step("  and on the server", until_=lambda: a.pending() == 0 and lying() == 0, seconds=600)
    step("  taken back", "cmd undo"); step("  and on the server", until_=lambda: a.pending() == 0 and lying() == n, seconds=600)
    check(many("Email") >= was + LETTERS, "no letter is lost", (was, many("Email")))
    a.do("cmd search", "wait 300"); step("  searched while typing", "type nino 77"); a.do("key esc", "key esc")
    world.restart(); a = app[0]
    step("  after a restart", until_=lambda: int(a.tell("count")[1].split()[0]) >= LETTERS)

kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts" or (t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names)))]
code = kit.run([])
world.end()
sys.exit(code)
