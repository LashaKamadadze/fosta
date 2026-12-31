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
    step("  taken back", "key ctrl+z", until_=lambda: not any(p["name"].startswith("Reader ") for p in a.json("people")) if PEOPLE <= 5000 else True)
    step("  and on the server", until_=rest(0), seconds=600)
    check(set(ids("ContactCard")) == before, "those from before are left", len(ids("ContactCard")))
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
