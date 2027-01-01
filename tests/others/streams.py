"""James: does an Email/set still get its answer when event streams are open that nobody reads, or were left? streams.py open|left|none N"""
import os, sys, socket, random
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
how, n = sys.argv[1], int(sys.argv[2])
a = Server("ana"); A, B = a.box(role="inbox")["id"], a.box(role="archive")["id"]
for i in range(20): deliver("ana", f"X {i}")
until(lambda: len(a.emails()) == 20, 40); ids = [e["id"] for e in a.emails()]; at = {x: A for x in ids}; flag = dict.fromkeys(ids, False)
host, port = URL[7:].split(":"); held = []
def stream():
    s = socket.create_connection((host, int(port))); s.sendall(f"GET /eventSource?types=*&closeAfter=no&ping=30 HTTP/1.1\r\nHost: localhost\r\nAuthorization: {a.auth}\r\n\r\n".encode()); time.sleep(.2); return s
for i in range(n if how != "none" else 0):
    s = stream()
    if how == "left": s.close()
    else: held.append(s)
r = random.Random(3); print(how, n, "streams", flush=True)
for k in range(150):
    ups = {}
    for x in r.sample(ids, 10):
        u = {}
        if r.random() < .5: at[x] = A if at[x] == B else B; u["mailboxIds"] = {at[x]: True}
        if r.random() < .6 or not u: flag[x] = not flag[x]; u["keywords/$flagged"] = True if flag[x] else None
        ups[x] = u
    t = time.time()
    try: a.ask("Email/set", update=ups)
    except Exception as e: print("round", k, f"{time.time() - t:.0f} s", repr(e)[:80]); break
else: print("150 rounds answered")
