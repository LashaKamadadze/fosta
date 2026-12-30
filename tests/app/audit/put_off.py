"""358: a letter that the server puts off ('rate limit exceeded, try again later') still counts among what waits after a restart, is said, and goes
once the server takes it.  RUN=../audit/put_off.py tests/app/withdraw.sh"""
import os, subprocess, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
def admin(method, path, body=None):
    r = urllib.request.Request(os.environ["URL"] + "/api/" + path, data=json.dumps(body).encode() if body is not None else None, method=method,
                               headers={"Authorization": "Basic " + base64.b64encode(b"admin:admin-secret").decode(), "Content-Type": "application/json"})
    return urllib.request.urlopen(r, timeout=10).read()
def limit(rate):
    if os.environ.get("STALWART_IS") == "1":
        count, seconds = {"2/1h": ("2", "3600")}.get(rate, ("0", "1"))
        return subprocess.run([sys.executable, "-B", "tests/stalwart/one.py", "limit", os.environ["URL"], count, seconds], check=True, capture_output=True, timeout=40).stdout
    admin("POST", "settings", [{"type": "clear", "prefix": "queue.limiter.inbound."}, {"type": "insert", "prefix": None, "assert_empty": False, "values": [
        ["queue.limiter.inbound.sender.key.0", "sender_domain"], ["queue.limiter.inbound.sender.key.1", "rcpt"], ["queue.limiter.inbound.sender.rate", rate], ["queue.limiter.inbound.sender.enable", "true"]]}])
    return admin("GET", "reload")
@test("358")
def put_off_and_started_again():
    a = App("off", size="1280x860")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    note(limit("2/1h"))
    for i in range(5): a.do(f'do send "Put {i}" beka@example.org')
    time.sleep(12)
    there = lambda: sorted(e["subject"] for e in beka.emails() if e["subject"].startswith("Put"))
    out = lambda: [(o["subject"], o["state"], o["error"]) for o in a.model("none")["outbox"]]
    note(f"arrived {there()}; outbox {out()}; pending {a.pending()}; said {[x['error'] for x in a.model('none')['accounts']]}"); a.shot("off-before")
    before, late = a.pending(), [o[0] for o in out()]
    if not check(late, "the server puts some off"): return a.quit()
    a.quit(); a = App("off", size="1280x860")
    until(lambda: a.model("none")["accounts"] and a.model("none")["accounts"][0]["state"] == 0, 15)
    now = [a.pending()]
    for _ in range(20): time.sleep(.1); now.append(a.pending())
    note(f"pending before {before}, after the restart {sorted(set(now))}; outbox {out()}"); a.shot("off-after")
    check(min(now) >= len(late), "they count among what waits, all the time", now); check([o[0] for o in out()] == late, "and stand in the outbox", out())
    limit("100000/1s")
    becomes(lambda: there() == [f"Put {i}" for i in range(5)], "then all go, each once", 90); note(str(there()))
    becomes(lambda: a.pending() == 0, "and nothing waits", 20)
    a.quit()
sys.exit(kit.run([]))
