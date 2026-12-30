"""An address book and a calendar are read beside the window (499): dropped one right after the other they come in in their order, are on
the server, and each is taken back by its own Ctrl+Z.  RUN=books.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs in

def people(): return {x.get("name", {}).get("full") for x in ana.ask("ContactCard/get", ids=None)["list"]}
def dates(): return {x["title"] for x in ana.ask("CalendarEvent/get", ids=None)["list"]}

@test("499")
def one_after_the_other():
    a = app[0]; before, days = people(), dates()
    with open(DIR + "/book.csv", "w") as f: f.write("Name,Email\n" + "".join(f"Reader {i},reader{i}@letters.example\n" for i in range(120)) + ",\n")
    with open(DIR + "/next.vcf", "w") as f: f.write("".join(f"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:{n}\r\nEMAIL:{m}\r\nEND:VCARD\r\n" for n, m in (("Reader 5", "reader5@letters.example"), ("Late Reader", "late@letters.example"))))
    five = os.path.dirname(os.path.dirname(os.path.abspath(__file__))) + "/files/five.ics"
    a.do("cmd go-inbox", "wait 300", *[f"drop 420 700 {f}" for f in (DIR + "/book.csv", DIR + "/next.vcf", five)])
    check(until(lambda: a.tell('expect "Imported 5 events"')[0], 20), "the last one says its number"); a.shot("books")
    a.quiet(); mine = {f"Reader {i}" for i in range(120)}
    check(until(lambda: people() - before == mine | {"Late Reader"}, 40), "everybody is on the server, and nobody twice", len(people()))
    check(until(lambda: dates() - days == {f"Drop {i}" for i in range(1, 6)}, 20), "and the events", dates())
    a.do("key ctrl+z"); check(until(lambda: dates() == days, 30), "Ctrl+Z takes the events", dates())
    a.do("key ctrl+z"); check(until(lambda: people() - before == mine, 30), "then the second book: only who was new in it", len(people()))
    a.do("key ctrl+z"); check(until(lambda: people() == before, 60), "then the first one", len(people()))

names = sys.argv[1:]
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts" or (t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names)))]
sys.exit(kit.run([]))
