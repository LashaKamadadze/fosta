"""The very request that James does not answer (log/jaS1, 385), with nothing of Fosta: replay.py"""
import os, sys, random
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); I, V = a.box(role="inbox")["id"], a.box(role="archive")["id"]
for i in range(22): deliver("ana", f"R {i}")
until(lambda: len(a.emails()) == 22, 40); ids = [e["id"] for e in a.emails()]
F = "keywords/$flagged"
def go(ups, **more):
    t = time.time()
    try: r = a.ask("Email/set", update=ups, **more); return time.time() - t, r.get("notUpdated")
    except Exception as e: return time.time() - t, repr(e)[:80]
for n in range(12):
    x = random.sample(ids, 10); k = dict(zip((22, 11, 12, 5, 14, 10, 20, 13, 6, 4), x))
    was = {13: (V, 0), 11: (V, 0), 10: (V, 1), 14: (V, 0), 12: (I, 0), 4: (V, 1), 20: (I, 0), 5: (V, 0), 6: (V, 1), 22: (V, 1)}
    for j, (box, star) in was.items(): go({k[j]: {"mailboxIds": {box: True}, F: True if star else None}})
    body = {k[22]: {"mailboxIds": {I: True}}, k[11]: {F: True}, k[12]: {F: True}, k[5]: {"mailboxIds": {I: True}, F: True}, k[14]: {F: True}, k[10]: {F: None}, k[20]: {"mailboxIds": {V: True}}, k[13]: {"mailboxIds": {I: True}}, k[6]: {F: None}, k[4]: {"mailboxIds": {I: True}}}
    t = go(body, destroy=[]); print("time", n, t, flush=True)
    if t[0] > 5: print("others are answered:", len(a.boxes()), "a flag alone:", go({k[11]: {F: True}}), "a move alone:", go({ids[0]: {"mailboxIds": {V: True}}})); break
