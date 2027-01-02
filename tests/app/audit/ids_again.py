"""Does the server ever give the name (id) of something deleted to something new, in ordinary use, without being set back? 611 takes such a name for the proof that it was set back.
Thousands of letters, submissions, mailboxes, contacts, events and the rest are made and deleted, by one and by several at once, with a restart, a kill and every cleaning up in between.
  RUN=../audit/ids_again.py PROGRAM=/bin/sh tests/app/withdraw.sh"""
import collections, json, os, signal, subprocess, sys, threading, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import kit
from kit import Server, deliver, server, URL
ONE = os.environ["STALWART_IS"] == "1"
N = int(os.environ.get("IDS_N", "1"))
ana = Server("ana")
ever, again, made_n, refused = collections.defaultdict(dict), [], collections.Counter(), collections.Counter()
lock, stage, count = threading.Lock(), [""], [0]
def new(kind, i, what):
    with lock:
        if i in ever[kind]: again.append((kind, i, ever[kind][i], f"{stage[0]}: {what}"))
        ever[kind][i] = f"{stage[0]}: {what}"; made_n[kind] += 1
def number():
    with lock: count[0] += 1; return count[0]
def put(kind, things, step=50): # makes them and gives their names
    ids = []
    for at in range(0, len(things), step):
        r = ana.ask(f"{kind}/set", create={f"c{i}": t for i, t in enumerate(things[at:at + step])})
        for c, x in (r.get("created") or {}).items():
            new(kind, x["id"], c); ids.append(x["id"])
            if kind == "Email" and x.get("threadId"): new("Thread", x["threadId"], c)
            if x.get("blobId") and kind == "Email": new("Blob", x["blobId"], c)
        for c, e in (r.get("notCreated") or {}).items():
            with lock: refused[f"{kind}: {json.dumps(e)[:150]}"] += 1
    return ids
def gone(kind, ids, step=50, **more):
    for at in range(0, len(ids), step):
        r = ana.ask(f"{kind}/set", destroy=ids[at:at + step], **more)
        for c, e in (r.get("notDestroyed") or {}).items():
            with lock: refused[f"{kind} not deleted: {json.dumps(e)[:150]}"] += 1
drafts, identity = ana.box(role="drafts")["id"], None
got = ana.ask("Identity/get", ids=None)["list"]
identity = got[0]["id"] if got else ana.ask("Identity/set", create={"i": {"name": "Ana", "email": "ana@example.org"}})["created"]["i"]["id"]
book, calendar = ana.ask("AddressBook/get", ids=None)["list"][0]["id"], ana.ask("Calendar/get", ids=None)["list"][0]["id"]
def letter(to="beka"):
    n = number(); return {"mailboxIds": {drafts: True}, "keywords": {"$draft": True}, "from": [{"email": "ana@example.org"}], "to": [{"email": f"{to}@example.org"}], "subject": f"q{n}x{n * 7919}", "messageId": [f"ids{n}@example.org"],
        "bodyValues": {"1": {"value": f"word {n}"}}, "textBody": [{"partId": "1", "type": "text/plain"}]}
card = lambda: {"@type": "Card", "version": "1.0", "uid": f"card-{number()}", "name": {"full": f"Card {count[0]}"}, "addressBookIds": {book: True}}
event = lambda: {"@type": "Event", "uid": f"event-{number()}", "title": f"Event {count[0]}", "start": "2031-01-01T10:00:00", "duration": "PT1H", "timeZone": "Etc/UTC", "calendarIds": {calendar: True}}
def submissions(n, how): # held and withdrawn, or really sent
    ids = put("Email", [letter() for _ in range(n)]); held = {"parameters": {"HOLDFOR": "3600"}} if how == "held" else {}
    subs = put("EmailSubmission", [{"identityId": identity, "emailId": e, "envelope": {"mailFrom": {"email": "ana@example.org", **held}, "rcptTo": [{"email": "beka@example.org"}]}} for e in ids], 20)
    if how == "held":
        for at in range(0, len(subs), 20): ana.ask("EmailSubmission/set", update={s: {"undoStatus": "canceled"} for s in subs[at:at + 20]})
    return ids, subs
def round_(all_of_it=True, times=1): # all_of_it: nothing is left; else the newest go and the older ones stay
    for _ in range(times):
        kinds = {"Email": [letter() for _ in range(300 * N)], "ContactCard": [card() for _ in range(150 * N)], "CalendarEvent": [event() for _ in range(150 * N)],
                 "Mailbox": [{"name": f"Box {number()}"} for _ in range(60 * N)], "Calendar": [{"name": f"Cal {number()}"} for _ in range(10)], "AddressBook": [{"name": f"Book {number()}"} for _ in range(10)],
                 "Identity": [{"name": f"I {number()}", "email": "ana@example.org"} for _ in range(5)]}
        for kind, things in kinds.items():
            ids = put(kind, things); more = {"onDestroyRemoveEmails": True} if kind == "Mailbox" else {}
            gone(kind, ids if all_of_it else ids[len(ids) // 3:], **more)
        for how in ("held", "sent"):
            ids, subs = submissions(40 * N, how); cut = 0 if all_of_it else 5
            gone("EmailSubmission", subs[cut:]); gone("Email", ids[cut:])
def everything(): # as empty as it was at the beginning, or emptier
    for kind in ("EmailSubmission", "Email"):
        while ids := ana.ask(f"{kind}/query", limit=500)["ids"]: gone(kind, ids)
    for kind in ("ContactCard", "CalendarEvent"):
        ids = [x["id"] for x in ana.ask(f"{kind}/get", ids=None)["list"]]; gone(kind, ids)
    keep = {"Mailbox": lambda x: x["role"], "Calendar": lambda x: x["id"] == calendar, "AddressBook": lambda x: x["id"] == book, "Identity": lambda x: x["id"] == identity}
    for kind, held in keep.items(): gone(kind, [x["id"] for x in ana.ask(f"{kind}/get", ids=None)["list"] if not held(x)])
def admin(path=None, call=None):
    a = ["curl", "-sS", "-m", "60", "-u", "admin:admin-secret"] + (["-H", "Content-Type: application/json", "--data-binary", json.dumps({"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [call]}), URL + "/jmap/"] if call else [URL + path])
    return subprocess.run(a, capture_output=True, text=True).stdout[:400]
def clean():
    if not ONE: return [admin(f"/api/store/purge/{p}") for p in ("data", "blob", "in-memory/default", "account", "account/ana")]
    said = [admin(call=["x:Task/set", {"create": {"t": {"@type": "StoreMaintenance", "maintenanceType": k}}}, "0"]) for k in ("purgeData", "purgeBlob", "purgeAccounts")]
    # The accounts' own are put off by some minutes, so that not all begin at once: told to begin now, and waited for
    now, end, hurried = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), time.time() + 240, []
    while time.time() < end:
        tasks = json.loads(subprocess.run(["curl", "-sS", "-m", "60", "-u", "admin:admin-secret", "-H", "Content-Type: application/json", "--data-binary", json.dumps({"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"],
            "methodCalls": [["x:Task/get", {"ids": None}, "0"]]}), URL + "/jmap/"], capture_output=True, text=True).stdout)["methodResponses"][0][1]["list"]
        ours = [t for t in tasks if "Maintenance" in t["@type"]]
        if not ours and time.time() > end - 236: break
        for t in ours:
            if t["id"] not in hurried: hurried.append(t["id"]); said.append(admin(call=["x:Task/set", {"update": {t["id"]: {"status": {"@type": "Pending", "due": now}}}}, "0"]))
        time.sleep(1)
    return said + [f"{len(hurried)} put off, still waiting: {len(ours)}"]
def at(name): stage[0] = name; print(f"{time.strftime('%H:%M:%S')} {name}", flush=True)
def restart(kill=False):
    if kill: os.kill(int(open(os.environ["DIR"] + "/pid").read()), signal.SIGKILL); time.sleep(1)
    server("stop"); server("start")

failed = []
if not os.environ.get("IDS_CLEAN_ONLY"): # else only what comes with the cleaning up
    at("made and deleted"); round_(times=2)
    at("the newest deleted, older ones stay"); round_(False)
    at("several at once")
    def many():
        try: round_()
        except Exception as e: failed.append(f"{type(e).__name__}: {str(e)[:300]}")
    threads = [threading.Thread(target=many) for _ in range(3)]; [t.start() for t in threads]; [t.join() for t in threads]
    at("delivered from outside")
    for i in range(60): deliver("ana", f"d{i}x{i * 7919}")
    time.sleep(3); there = {}
    for e in ana.emails():
        if e["subject"].startswith("d"): new("Email", e["id"], e["subject"]); there[e["id"]] = 1
    gone("Email", list(there)); print("   delivered and deleted:", len(there))
    at("after a restart"); restart(); round_()
    at("deleted, then a restart, then new ones"); everything(); restart(); round_()
    at("killed"); round_(False); restart(True); round_()
else: at("made and deleted"); round_()
at("cleaned up"); print("  ", clean()); time.sleep(8); round_()
at("all deleted, cleaned up, restarted"); everything(); print("  ", clean()); time.sleep(8); restart(); round_(); round_(False)
at("the other way round: all deleted, killed, cleaned up"); everything(); restart(True); print("  ", clean()); time.sleep(8); round_()
print("made:", dict(made_n)); print("refused:", dict(refused)); print("failed:", failed)
by = collections.Counter(k for k, *_ in again)
for k, n in by.items(): print(f"GIVEN OUT AGAIN: {k} {n} times, for example", [a for a in again if a[0] == k][:3])
wanted = ("Email", "EmailSubmission", "Mailbox", "ContactCard", "CalendarEvent")
print("the first and last names:", {k: (list(v)[:3], list(v)[-3:]) for k, v in ever.items() if k != "Blob"})
print("IDS: never given out again" if not any(by[k] for k in wanted) and all(made_n[k] for k in wanted) and not failed else "IDS: SEE ABOVE")
