"""Letters that change places in one Email/set, with nothing of Fosta: does the server answer? crossing.py [together|apart]"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); A, B = a.box(role="inbox")["id"], a.box(role="archive")["id"]
for i in range(20): deliver("ana", f"X {i}")
until(lambda: len(a.emails()) == 20, 30); ids = [e["id"] for e in a.emails()]; at = {x: A for x in ids}
def go(ups):
    t = time.time()
    try: r = a.ask("Email/set", update=ups); return time.time() - t, r.get("notUpdated")
    except Exception as e: return time.time() - t, repr(e)[:100]
for x in ids[:5]: go({x: {"mailboxIds": {B: True}}}); at[x] = B
if "mixed" in sys.argv:
    import random; r = random.Random(5); flag = dict.fromkeys(ids, False)
    for n in range(250):
        ups = {}
        for x in r.sample(ids, 10):
            u = {}
            if r.random() < .6: at[x] = A if at[x] == B else B; u["mailboxIds"] = {at[x]: True}
            if r.random() < .6 or not u: flag[x] = not flag[x]; u["keywords/$flagged"] = True if flag[x] else None
            ups[x] = u
        t = go(ups)
        if t[0] > 5 or t[1]: print("round", n, t, json.dumps(ups)); break
    else: print("250 mixed rounds, all answered")
    print("and after that, one letter:", go({ids[0]: {"mailboxIds": {A: True}}})); sys.exit()
for n in range(60):
    for x in ids: at[x] = A if at[x] == B else B
    ups = {x: {"mailboxIds": {at[x]: True}} for x in ids}
    if "apart" in sys.argv: s = [go({x: u for x, u in ups.items() if u["mailboxIds"].get(M)}) for M in (A, B)]
    else: s = [go(ups)]
    if any(x[0] > 5 or x[1] for x in s): print("round", n, s); break
else: print("60 rounds, all answered")
print("and after that, one letter:", go({ids[0]: {"mailboxIds": {A: True}}}))
