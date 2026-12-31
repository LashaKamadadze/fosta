"""A year with two computers and a phone, by seed: two programs and plain JMAP, CardDAV and CalDAV act on one account in random order, now and then without a line,
killed, or ended and started again. A list is kept of what must be true. After each quiet moment the list, the server and both programs have to say the same:
nothing is gone, doubled, back again, or shown otherwise than it lies on the server.
  RUN=year.py tests/app/withdraw.sh [SEED [HOW MANY [ROUNDS [STEPS]]] | part of a test's name]     without: the seeds of the gate. What was done stands in SHOTS/year-SEED.log

How the list works. Everything is a thing (a letter, a mailbox, a contact ...) with some facts (where, star, name ...), and each fact has the values that a person
would accept. Whoever acts leaves one value, his own. Two only when two people meet: one acted on what he saw, and another one had changed the same fact and he
could not know. ANY: it only has to be there, as with a letter that is put into a mailbox while somebody else deletes it."""
import sys
sys.dont_write_bytecode = True
import datetime, random
import kit, desks
from kit import *
from desks import Desk, ana, beka

ANY = "any"
GATE = (3, 8, 21, 25)
COLOURS = {"red": (200, 30, 40), "green": (20, 150, 60), "blue": (30, 60, 200)}
SENDERS = [f"s{i}@example.net" for i in range(4)]
first = lambda name: name.split(" ")[0]
utc = datetime.timezone.utc
START = int(datetime.datetime(2027, 3, 1, 6, tzinfo=utc).timestamp())  # ten in the morning in Tbilisi
def stamp(t): return datetime.datetime.fromtimestamp(t + 4 * 3600, utc).strftime("%Y-%m-%dT%H:%M:%S")
def moment(s, zone="Asia/Tbilisi"): return int(datetime.datetime.strptime(s[:19], "%Y-%m-%dT%H:%M:%S").replace(tzinfo=utc).timestamp()) - (4 * 3600 if zone == "Asia/Tbilisi" else 0)
def seconds(s):
    d, h, m_, x = (int(v or 0) for v in re.fullmatch(r"P(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)S)?)?", s).groups())
    return d * 86400 + h * 3600 + m_ * 60 + x

# ── What each of the three holds, in the same words ─────────────
def add(out, key, **facts):
    if key in out: out[key]["n"] += 1; out[key].setdefault("twins", []).append(facts)
    else: out[key] = {"n": 1, **facts}
def snoozed(where, at): return at if "snoozed" in where else 0
def ask_all(*calls):
    body = {"using": ana.using, "methodCalls": [[m, {"accountId": ana.id, **a}, str(i)] for i, (m, a) in enumerate(calls)]}
    said = json.loads(ana.http("/jmap/", json.dumps(body).encode()))["methodResponses"]
    for m, a, _ in said:
        if m == "error": raise RuntimeError(a)
    return [a for _, a, _ in said]
class There(dict): pass
def there(tries=5):
    """The server"""
    boxes, _, mails, cards, events, scripts = ask_all(("Mailbox/get", {"ids": None}), ("Email/query", {"limit": 1000}),
        ("Email/get", {"#ids": {"resultOf": "1", "name": "Email/query", "path": "/ids"}, "properties": ["id", "subject", "keywords", "mailboxIds"]}),
        ("ContactCard/get", {"ids": None}), ("CalendarEvent/get", {"ids": None}), ("SieveScript/get", {"ids": None}))
    out = There(); out.ids, out.box = {}, {}
    out.state = mails["state"]
    out.raw = {"boxes": boxes["list"], "mails": mails["list"], "cards": cards["list"], "events": events["list"]}
    names = {b["id"]: b["role"] or ({"Snoozed": "snoozed", "Archive": "archive"}.get(b["name"]) or first(b["name"])) for b in boxes["list"]}
    for b in boxes["list"]:
        out.box[names[b["id"]]] = b["id"]
        if first(b["name"]).startswith("Box"): add(out, ("box", first(b["name"])), name=b["name"], parent=names.get(b["parentId"], ""))
        elif names[b["id"]] in ("archive", "snoozed"): add(out, ("role", names[b["id"]]))
    for e in mails["list"]:
        s, k = e["subject"] or "", e["keywords"]
        if s.startswith("Draft"):
            if "$draft" in k: add(out, ("draft", s), id=e["id"])
            continue
        if not s.startswith("Letter"): continue
        where = frozenset(names.get(i, "?") for i in e["mailboxIds"])
        at = [int(w[13:]) for w in k if w.startswith("fosta-snooze-")]
        key = ("letter", s); out.ids.setdefault(key, []).append(e["id"])
        add(out, key, where=where, seen="$seen" in k, star="$flagged" in k, junk="$junk" in k, labels=frozenset(w for w in k if w.startswith("lab")), until=snoozed(where, max(at, default=0)))
    uids = {c.get("uid", ""): first((c.get("name") or {}).get("full") or "?") for c in cards["list"]}
    for c in cards["list"]:
        name = (c.get("name") or {}).get("full") or "?"
        key = ("group" if c.get("kind") == "group" else "person", first(name)); out.ids.setdefault(key, []).append(c["id"])
        if key[0] == "group": add(out, key, name=name, members=frozenset(uids[u] for u, on in (c.get("members") or {}).items() if on and u in uids))
        else: add(out, key, name=name, emails=frozenset(x["address"] for x in (c.get("emails") or {}).values()), phones=frozenset(x["number"] for x in (c.get("phones") or {}).values()),
                  notes=frozenset("\n".join(x["note"] for x in (c.get("notes") or {}).values()).split("\n")), photo=any(x.get("kind") == "photo" for x in (c.get("media") or {}).values()))
    for e in events["list"]:
        key = ("event", first(e.get("title") or "?")); out.ids.setdefault(key, []).append(e["id"])
        rule = e.get("recurrenceRule") or (e.get("recurrenceRules") or [None])[0]
        days = e.get("recurrenceOverrides") or {}
        add(out, key, title=e["title"], start=moment(e["start"], e.get("timeZone")), length=seconds(e.get("duration") or "PT0S"), rule=rule and rule["frequency"].lower() or "",
            off=sum(bool(d.get("excluded")) for d in days.values()), changed=frozenset((d.get("title") or e["title"], moment(d.get("start") or r, e.get("timeZone"))) for r, d in days.items() if not d.get("excluded")))
    try: out.script = "".join(ana.blob(s["blobId"]).decode() for s in scripts["list"] if s["isActive"])
    except RuntimeError: # replaced between the two questions
        if not tries: raise
        return there(tries - 1)
    return out
def here(d):
    """A program"""
    m, people, cal, rules = d.a.model(), d.a.json("people"), d.a.json("calendar"), d.a.json("rules")
    out = There(); out.last, out.again, out.held, out.pending, out.raw = m["last"], rules["again"], rules["held"], m["pending"], m
    names = {b["jid"]: ROLES.get(b["role"]) or first(b["name"]) for b in m["boxes"]}
    out.box = {b["name"]: b for b in m["boxes"]}
    word = {l["name"]: l["keyword"] for l in m["labels"]}
    for b in m["boxes"]:
        if not b["role"]: add(out, ("box", first(b["name"])), name=b["name"], parent=names.get(b["parent"], ""))
        elif names[b["jid"]] in ("archive", "snoozed"): add(out, ("role", names[b["jid"]]))
    for e in m["emails"]:
        if e["subject"].startswith("Draft") and "draft" in e["flags"]: add(out, ("draft", e["subject"]), id=e["jid"])
        if not e["subject"].startswith("Letter"): continue
        where, f = frozenset(names.get(j, "?" + j) for j in e["boxes"]), e["flags"]
        add(out, ("letter", e["subject"]), where=where, seen="seen" in f, star="star" in f, junk="junk" in f, labels=frozenset(word.get(l, l) for l in e["labels"]), until=snoozed(where, e["snooze"]))
    for c in people:
        if c["group"]: add(out, ("group", first(c["name"])), name=c["name"], members=frozenset(first(n) for n in c["names"] if n != "?"))
        else:
            tone = c.get("tone") and next((k for k, t in COLOURS.items() if all(abs((c["tone"][2] >> 16 - 8 * i & 255) - t[i]) < 14 for i in range(3))), "?")
            add(out, ("person", first(c["name"])), name=c["name"], emails=frozenset(c["emails"]), phones=frozenset(c["phones"]), notes=frozenset(c["notes"].split("\n")), photo=tone or "")
    changed = {}
    for e in cal["events"]:
        if e["recurrence"]: changed.setdefault(e["uid"], set()).add((e["title"], e["start"]))
    for e in cal["events"]:
        if not e["recurrence"]: add(out, ("event", first(e["title"])), title=e["title"], start=e["start"], length=e["end"] - e["start"], rule=(re.findall(r"FREQ=(\w+)", e["rrule"]) or [""])[0].lower(),
                                    off=e["exdates"], changed=frozenset(changed.get(e["uid"], ())))
    for r in rules["rules"]: add(out, ("rule", first(r["name"])), on=r["on"], what=r["if"], box=names.get(r["box"], "?"))
    for a in rules["blocked"]: add(out, ("block", a))
    return out
NOT_THERE = ("rule", "block")  # what the server has only as a script
def differ(a, b):
    """Facts that are not the same in both"""
    out = []
    for k in sorted({*a, *b}, key=str):
        if k[0] in NOT_THERE and (hasattr(a, "script") or hasattr(b, "script")): continue
        x, y = a.get(k, {"n": 0}), b.get(k, {"n": 0})
        for f in sorted({*x, *y} - {"twins"}):
            if (x["n"] == 0 or y["n"] == 0) and f != "n": continue
            v, w = x.get(f), y.get(f)
            if f == "photo" and (type(v) is bool or type(w) is bool): v, w = bool(v), bool(w)
            if v != w: out.append((k, f, v, w))
    return out

# ── The list ────────────────────────────────────────────────────
class Year:
    def __init__(self, seed, a, b):
        self.r, self.seed, self.desks, self.log, self.n = random.Random(seed), seed, (a, b), [], 0
        self.true = {}                       # thing: {fact: set of values}
        self.fresh = {a: {}, b: {}}          # what this computer has done that the server may not have: (thing, fact): when, and what it was before
        self.undo, self.redo = {a: [], b: []}, {a: [], b: []}
        self.seen, self.words, self.ended = {}, {}, {}      # of drafts: {subject: {word: who}}, and those that were sent or thrown away
        self.boxed = self.renamed = False    # a mailbox was changed since the last quiet moment; renamed on the phone
        self.by = {}                         # who has changed a fact last
        self.hot, self.copied = [], set()    # touched last; letters that somebody has copied may lie in two mailboxes, no others
        self.bad = []
    def say(self, x): self.log.append(f"{time.time() - self.t:6.1f} {x}")
    def wrong(self, x): self.bad.append(x); self.say(f"WRONG {x}")
    def number(self): self.n += 1; return self.n
    def pick(self, keys):
        """Mostly the same few things: only there do people meet"""
        hot = [k for k in keys if k in self.hot[-6:]]
        return self.r.choice(hot if hot and self.r.random() < .6 else keys)

    def unsent(self, d):
        """Has this computer something that the server has not? Clears the note when not"""
        if not self.fresh[d]: return False
        if d.alive() and d.line.how == "on":
            m = d.a.model("none")
            if not m["pending"] and m["accounts"][0]["state"] == 0 and not d.a.json("rules")["held"] and all(time.time() - t > .3 for t, _ in self.fresh[d].values()): self.fresh[d] = {}; return False
        return True
    def note(self, who, key, fact, old, new, server):
        """One fact was changed by somebody"""
        others = any((key, f) in self.fresh[d] for d in self.desks if d is not who and self.unsent(d) for f in (fact, "n") + (("where",) if fact in ("until", "junk", "seen") else ()))
        at = server.get(key, {"n": 0}); is_ = at.get(fact) if at["n"] or fact == "n" else None
        if fact == "photo": is_, old_ = bool(is_), bool(old)
        else: old_ = old
        if fact == "n" and not new and any(k == key and f != "photo" for k, f, *_ in differ({key: self.was}, {key: at})): others = True # deleted as something that it no longer was
        if fact == "n" and not new and any(x.get("parent") == key[1] for k, x in server.items() if k[0] == "box" and k not in self.gone): others = True
        mine = self.fresh.get(who, {}).get((key, fact)) # then the server may still have what was there before it
        met = others or (is_ != old_ and not (mine and is_ == (bool(mine[1]) if fact == "photo" else mine[1])))
        if who in self.fresh:
            t, was = self.fresh[who].get((key, fact), (0, old)); self.fresh[who][key, fact] = (time.time(), was)
        t = self.true.setdefault(key, {})
        if fact == "n" and not met and new == 0: t["n"] = {0}; return
        if fact != "n" and any((key, "n") in self.fresh[d] for d in self.desks if d is not who): t["n"] = t.get("n", set()) | {0, 1}
        t[fact] = {x for x in t.get(fact, {old}) | {new, old} if x is not None} if met else {new}
        if fact == "where" and new and any((("box", b), "n") in self.fresh[d] for b in new for d in self.desks if d is not who): t["where"], t["junk"], t["until"] = {ANY}, {ANY}, {ANY} # that mailbox is just being deleted
        if fact == "box" and any((("box", new), "n") in self.fresh[d] for d in self.desks if d is not who): t["box"], t["on"] = {ANY}, {ANY}
        if fact == "parent" and new and any((("box", new), "n") in self.fresh[d] for d in self.desks if d is not who): self.true["box", new]["n"] = {0, 1} # with another one in it the server does not delete it, and that is said
        if met: self.say(f"      met: {key} {fact}: {t[fact]}")
    def acted(self, who, what, before, after, mine, server, want=None):
        """What an action has changed: only the things and facts that it is about (mine) count, the rest is what came from the others just then"""
        diff = []
        for key, f, old, new in differ(before, after):
            if not mine(key, f): continue
            if f == "n":
                diff.append((key, "n", old, new))
                for g, v in (before if new < old else after)[key].items():
                    if g not in ("n", "twins"): diff.append((key, g, v if new < old else None, None if new < old else v))
            else: diff.append((key, f, old, new))
        self.say(f"{who if type(who) is str else who.name}: {what}   {[(k[1], f, short(o), short(n)) for k, f, o, n in diff]}")
        gone = {k for k, f, o, n in diff if f == "n" and not n}
        for k in after if what[:10] == "everything" else (): # one that came just then may have been among them
            if k[0] == "letter" and k not in before and k in self.true: self.true[k]["seen"] = {ANY}
        for key, facts in (want or {}).items():
            if key[0] == "letter" and "where" in facts and after.get(key, {}).get("where") != facts["where"]: facts = {f: v for f, v in facts.items() if f not in ("junk", "until")} # with the place, below
            for f, v in facts.items():
                got, known = after.get(key, {"n": 0}).get(f), self.true.get(key, {})
                if got == v or ANY in known.get(f, ()) or (got in known.get(f, ()) and (got != before.get(key, {"n": 0}).get(f) or self.by.get((key, f), who) is not who)) or (f != "n" and key not in after and 0 in known.get("n", ())): continue # what another one did has just come
                self.wrong(f"{who if type(who) is str else who.name}: {what}: at once {key[1]} should have {f} {short(v)}, and has {short(got)}")
        self.gone = gone | {k for k, f, *_ in diff if f == "parent"} # with it, or moved out of it in the same action
        self.boxed |= any(k[0] == "box" for k, *_ in diff)
        self.hot += {k: 0 for k, *_ in diff if what[:10] != "everything"}
        self.copied |= {k for k, f, o, n in diff if f == "where" and n and what.startswith("copy")}
        for key, f, old, new in diff:
            if f != "n" and (key in gone or new is None): continue
            self.by[key, f] = who; self.was = before.get(key, {"n": 0}); self.note(who, key, f, old, new, server)
        for k in gone: # what pointed there
            if k[0] == "box":
                for t, facts in self.true.items():
                    if t[0] == "letter" and ANY not in facts["where"] and any(k[1] in w for w in facts["where"]): facts["where"], facts["junk"], facts["until"] = {ANY}, {ANY}, {ANY}; self.say(f"      {t[1]} may be anywhere")
                    if t[0] == "box" and k[1] in facts["parent"]: facts["parent"] = {ANY}
                    if t[0] == "rule": facts["box"] = {ANY}; facts["on"] = {ANY}
            if k[0] == "person":
                for t, facts in self.true.items():
                    if t[0] == "group": facts["members"] = {m - {k[1]} if m != ANY else m for m in facts["members"]}
        return diff

    # What a computer does: seen before and after
    def do(self, d, what, command, mine, want=None):
        before, server = here(d), there()
        if any(mine(k, f) for k, f, *_ in differ(self.seen[d], before)): want = None # it has just become otherwise than it was when this was decided
        ok, said = d.tell(command)
        after = here(d)
        if not ok: self.say(f"{d.name}: {what}: refused: {said}"); return
        diff = self.acted(d, what, before, after, mine, server, want and want(before, after))
        if diff and after.last: self.undo[d].append({"name": after.last, "diff": diff, "t": time.time(), "held": after.held > before.held, "mine": mine}); self.redo[d] = []
        return diff
    def through_time(self, d, back):
        """Undo and Redo: whatever nobody has touched since is as it was"""
        before, server = here(d), there()
        frm, to = (self.undo[d], self.redo[d]) if back else (self.redo[d], self.undo[d])
        while frm and frm[-1]["name"] != (before.last if back else before.again): self.say(f"{d.name}: no longer there for {'undo' if back else 'redo'}: {frm.pop()['name']}")
        if not frm: return
        e = frm.pop()
        d.tell("cmd undo" if back else "cmd redo"); d.tell("wait 50")
        after = here(d); want = {}
        for key, f, old, new in e["diff"]:
            was, now = (new, old) if back else (old, new)
            there_ = before.get(key, {"n": 0})
            if (there_["n"] == was if f == "n" else there_["n"] and there_.get(f) == was) and now is not None and not (f != "n" and (key, "n") in [(k, g) for k, g, *_ in e["diff"]]): want.setdefault(key, {})[f] = now
        if back and after.last == before.last and not differ(before, after): self.say(f"{d.name}: undo {e['name']}: nothing happened"); d.tell("key esc"); return
        for key, x in want.items(): # moved on by somebody: there it stays, with what belongs to the place
            if key[0] == "letter" and "where" not in x and any(k == key and f == "where" for k, f, *_ in e["diff"]): x.pop("junk", 0); x.pop("until", 0)
        # A thing that another one deleted meanwhile, or a mailbox that is gone, does not come back
        for key in list(want):
            if key[0] == "letter" and want[key].get("where"):
                if any(b not in ("inbox", "archive", "trash", "junk", "snoozed") and ("box", b) not in after for b in want[key]["where"]): del want[key]
        facts = {(k, f) for k, f, *_ in e["diff"]}
        self.acted(d, f"{'undo' if back else 'redo'} {e['name']}", before, after, lambda k, f: (k, f) in facts or (k, "n") in facts, server, want)
        if (after.again if back else after.last) == e["name"]: to.append(e)

    # ── What a person does ──
    def look(self, d): self.seen[d] = here(d); return self.seen[d]
    def letters(self, v, but=()): return [k for k in v if k[0] == "letter" and not v[k]["where"] & set(but)]
    def step(self):
        r = self.r; self.wake()
        who = r.choices((*self.desks, "phone", "world"), (5, 5, 5, 2))[0]
        if who == "world": return self.arrives()
        if who == "phone": return self.phone()
        if not who.alive(): return self.fate(who, "start")
        k = r.random()
        if k < (.22 if self.seed % 2 else .10): return self.fate(who) # in every other year the line is bad
        if k < (.38 if self.seed % 2 else .30) and (self.undo[who] or self.redo[who]): return self.through_time(who, not self.redo[who] or (self.undo[who] and r.random() < .6))
        r.choices((self.mail, self.boxes, self.people, self.events, self.sort, self.drafts), (45, 14, 18, 12, 9, 7))[0](who)
    def arrives(self):
        for _ in range(self.r.choice((1, 1, 2, 3))):
            s, frm = f"Letter {self.number()}", self.r.choice(SENDERS)
            ruled = [a for a in SENDERS if any(k[0] == "rule" and a in x["what"] for k, x in self.true.items())]
            if self.boxed and frm in ruled: # a rule names its mailbox by the path: until the script has followed, a letter makes the one with the old name anew
                if len(ruled) == len(SENDERS): return
                frm = next(a for a in SENDERS if a not in ruled)
            deliver("ana", s, frm=f"Somebody <{frm}>", mail_from=frm, headers={"X-From": frm}); self.say(f"world: {s} from {frm}")
            where, junk = {frozenset({"inbox"})}, {False}
            if self.true.get(("block", frm), {"n": {0}})["n"] != {0}: where, junk = {ANY}, {ANY}
            if any(k[0] == "rule" and frm in x["what"] and x["n"] != {0} for k, x in self.true.items()): where, junk = {ANY}, {ANY}
            self.true["letter", s] = {"n": {1}, "where": where, "junk": junk, "seen": {False}, "star": {False}, "labels": {frozenset()}, "until": {0}, "from": frm}
    def mail(self, d):
        r, v = self.r, self.look(d); ls = self.letters(v)
        if not ls: return
        key = self.pick(ls); s, is_ = key[1], v[key]; one = lambda k, f: k == key
        what = r.choices(("star", "seen", "move", "archive", "trash", "junk", "snooze", "label", "copy", "several"), (10, 10, 16, 12, 14, 9, 10, 9, 3, 6))[0]
        name = d.name
        in_ = lambda *w, **more: lambda b, a: {key: {"where": frozenset(w), **more}}
        if what in ("star", "seen"):
            on = not is_[what]; self.do(d, f"{what} {on} {s}", f'do {what} "{s}" {"on" if on else "off"}', lambda k, f: k == key and f == what, lambda b, a: {key: {what: on}})
        elif what in ("move", "copy"):
            own = [k for k in v if k[0] == "box"]
            to = r.choice([v[k]["name"] for k in own] + ([] if what == "copy" else ["Inbox"])) if own else "Inbox"
            box = next((b for b in v.raw["boxes"] if b["name"] == to or (to == "Inbox" and b["role"] == 1)), None)
            if not box or (what == "copy" and is_["where"] & {"trash", "junk"}): return
            target = "inbox" if to == "Inbox" else first(to)
            self.do(d, f"{what} {s} to {target}", f'do {what} "{s}" ana@example.org/{box["name"]}', one, in_(*({target} | (is_["where"] if what == "copy" else set()))))
        elif what == "archive":
            if is_["where"] & {"inbox", "junk", "snoozed"} and len(is_["where"]) == 1: self.do(d, f"archive {s}", f'do archive "{s}"', one, in_("archive"))
        elif what == "trash":
            if is_["where"] == {"trash"}: self.do(d, f"destroy {s}", f'do trash "{s}"', one, lambda b, a: {key: {"n": 0}})
            else: self.do(d, f"trash {s}", f'do trash "{s}"', one, in_("trash"))
        elif what == "junk":
            on = "junk" not in is_["where"]; self.do(d, f"junk {on} {s}", f'do junk "{s}" {"on" if on else "off"}', one, lambda b, a: {key: {"where": frozenset({"junk"})}} if on else {key: {"junk": False}})
        elif what == "snooze":
            if any(w.startswith("Box") for w in is_["where"]): self.copied.add(key) # it stays where it was filed, and sleeps as well
            t = r.choice((4000000, 4000000, 18)) if "snoozed" not in is_["where"] else 0
            self.do(d, f"snooze {t} {s}", f'do snooze "{s}" {t}', one, (lambda b, a: {key: {"seen": False}}) if not t else None)
        elif what == "label":
            names = [l["name"] for l in v.raw["labels"]]; on = is_["labels"]
            if on and r.random() < .5: l = next(l["name"] for l in v.raw["labels"] if l["keyword"] in on); self.do(d, f"unlabel {s} {l}", f'do unlabel "{s}" {l}', lambda k, f: k == key and f == "labels")
            elif names: self.do(d, f"label {s} {names[0]}", f'do label "{s}" {r.choice(names)}', lambda k, f: k == key and f == "labels")
        elif what == "several":
            some = r.sample(ls, min(len(ls), 4))
            for k in some: pass
            self.do(d, "everything unread as read", f'do seen "Letter*" on', lambda k, f: k[0] == "letter" and f == "seen")
    def boxes(self, d):
        r, v = self.r, self.look(d); own = [k for k in v if k[0] == "box"]
        what = r.choices(("new", "rename", "move", "delete", "empty"), (6 if len(own) < 5 else 0, 4, 3, 3, 1))[0]
        if what == "new" or not own:
            n = f"Box{self.number()}"; up = v[r.choice(own)]["name"] if own and r.random() < .3 else ""
            self.do(d, f"new mailbox {n} in {up}", f'do box-new "{n}"' + (f" ana@example.org/{up}" if up else ""), lambda k, f: k == ("box", n), lambda b, a: {("box", n): {"n": 1, "parent": first(up)}})
            return
        key = self.pick(own); name = v[key]["name"]
        if what == "rename": n = f"{key[1]} {r.choice('abcdef')}{self.number()}"; self.do(d, f"rename {name} to {n}", f'do box-rename "ana@example.org/{name}" {n}', lambda k, f: k == key, lambda b, a: {key: {"name": n}})
        elif what == "move":
            to = r.choice([v[k]["name"] for k in own if k != key and v[k]["parent"] != key[1]] + [""])
            self.do(d, f"mailbox {name} into {to or 'the top'}", f'do box-move "ana@example.org/{name}"' + (f" ana@example.org/{to}" if to else ""), lambda k, f: k == key)
        elif what == "delete": self.do(d, f"delete mailbox {name}", f'do box-delete "ana@example.org/{name}"', lambda k, f: k[0] in ("box", "letter", "rule"), lambda b, a: {key: {"n": 0}})
        elif what == "empty":
            t = next((b["name"] for b in v.raw["boxes"] if b["role"] == 5), None)
            if t: self.do(d, "empty the trash", f'do box-empty "ana@example.org/{t}"', lambda k, f: k[0] == "letter")
    def people(self, d):
        r, v = self.r, self.look(d); own, groups = [k for k in v if k[0] == "person"], [k for k in v if k[0] == "group"]
        what = r.choices(("new", "phone", "notes", "rename", "photo", "delete", "merge", "group", "in", "out", "group-delete"), (7 if len(own) < 8 else 1, 4, 4, 3, 4, 3, 3, 2 if len(groups) < 3 else 0, 4, 2, 1))[0]
        if what == "new" or not own:
            n = f"Person{self.number()}"; self.do(d, f"new {n}", f'do contact-new "{n} First" {n.lower()}@example.net', lambda k, f: k == ("person", n), lambda b, a: {("person", n): {"n": 1}}); return
        if what == "group":
            who, n = r.choice(own), f"Group{self.number()}"
            self.do(d, f"new {n}", f'do contact-new "{n} Seed" {n.lower()}@example.net', lambda k, f: k == ("person", n))
            return
        key = self.pick(own); name = v[key]["name"]; one = lambda k, f: k == key; n = self.number()
        if v[key]["n"] > 1: return
        if what == "phone": self.do(d, f"phone of {name}: {n}", f'do contact-phone "{name}" +99532{n:07d}', lambda k, f: k == key and f == "phones", lambda b, a: {key: {"phones": frozenset({f"+99532{n:07d}"})}})
        elif what == "notes": self.do(d, f"notes of {name}: n{n}", f'do contact-notes "{name}" n{n}', lambda k, f: k == key and f == "notes", lambda b, a: {key: {"notes": frozenset({f"n{n}"})}})
        elif what == "rename": self.do(d, f"rename {name} N{n}", f'do contact-rename "{name}" {key[1]} N{n}', lambda k, f: k == key and f == "name", lambda b, a: {key: {"name": f"{key[1]} N{n}"}})
        elif what == "photo":
            c = r.choice([*COLOURS, "none"]) if v[key]["photo"] else r.choice([*COLOURS])
            self.do(d, f"photo of {name}: {c}", f'do contact-photo "{name}" ' + (c if c == "none" else f"{DIR}/{c}.png"), lambda k, f: k == key and f == "photo", lambda b, a: {key: {"photo": "" if c == "none" else c}})
        elif what == "delete": self.do(d, f"delete {name}", f'do contact-delete "{name}"', lambda k, f: k == key or (k[0] == "group" and f == "members"), lambda b, a: {key: {"n": 0}})
        elif what == "merge" and len(own) > 1:
            other = r.choice([k for k in own if k != key]); o = v[other]
            if o["n"] > 1 or (o["photo"] == "" and v[key]["photo"] == ""): pass
            self.do(d, f"merge {name} and {o['name']}", f'do contact-merge "{name}" {o["name"]}', lambda k, f: k in (key, other) or (k[0] == "group" and f == "members"),
                    lambda b, a: {key: {"emails": v[key]["emails"] | o["emails"], "phones": v[key]["phones"] | o["phones"]}, other: {"n": 0}})
        elif what in ("in", "out") and groups:
            g = r.choice(groups); self.do(d, f"{name} {what} {v[g]['name']}", f'do contact-{what} "{name}" {v[g]["name"]}', lambda k, f: k == g, lambda b, a: {g: {"members": v[g]["members"] | {key[1]} if what == "in" else v[g]["members"] - {key[1]}}})
        elif what == "group-delete" and groups: g = r.choice(groups); self.do(d, f"delete {g[1]}", f'do contact-delete "{v[g]["name"]}"', lambda k, f: k == g)
    def events(self, d):
        r, v = self.r, self.look(d); own = [k for k in v if k[0] == "event"]
        what = r.choices(("new", "edit", "day", "without", "delete"), (6 if len(own) < 7 else 1, 5, 3, 2, 3))[0]
        if what == "new" or not own:
            n = f"Event{self.number()}"; t = START + r.randrange(20) * 86400 + r.randrange(8) * 3600; rule = r.choice(("-", "FREQ=DAILY;COUNT=9", "FREQ=WEEKLY;COUNT=5"))
            self.do(d, f"new {n} {rule}", f'do event-new "{n} a" {t} 60 {rule}', lambda k, f: k == ("event", n), lambda b, a: {("event", n): {"n": 1, "start": t, "length": 3600}}); return
        key = self.pick(own); e = v[key]; one = lambda k, f: k == key; step = {"daily": 1, "weekly": 7}.get(e["rule"], 0) * 86400; n = self.number()
        if e["n"] > 1: return
        if what in ("day", "without") and not step: what = "edit"
        if what == "edit": # of a series all of it, which moves the changed days too
            t = e["start"] + r.choice((0, 3600, 86400 if not step else 1800)); new = f"{key[1]} e{n}"
            self.do(d, f"edit {e['title']}: {new}, {t - e['start']} s later", f'do event-edit "{e["title"]}" 0 {e["start"]} {t} {new}', one, lambda b, a: {key: {"title": new, "start": t}})
        elif what == "day":
            o = e["start"] + r.randrange(1, 4) * step; new = f"{key[1]} d{n}"
            if e["changed"] or e["off"]: return
            self.do(d, f"one day of {e['title']}: {new}", f'do event-edit "{e["title"]}" 1 {o} {o + 1800} {new}', one, lambda b, a: {key: {"changed": frozenset({(new, o + 1800)})}})
        elif what == "without":
            if e["changed"] or e["off"]: return
            self.do(d, f"{e['title']} without a day", f'do event-delete "{e["title"]}" 1 {e["start"] + r.randrange(1, 4) * step}', one, lambda b, a: {key: {"off": 1}})
        elif what == "delete": self.do(d, f"delete {e['title']}", f'do event-delete "{e["title"]}" 0 {e["start"]}', one, lambda b, a: {key: {"n": 0}})
    def sort(self, d):
        r, v = self.r, self.look(d); blocked, rules, own = [k[1] for k in v if k[0] == "block"], [k for k in v if k[0] == "rule"], [k for k in v if k[0] == "box"]
        what = r.choice(("block", "block", "unblock", "rule", "rule-delete", "rule-switch"))
        if what == "block" and len(blocked) < 2:
            a = r.choice([x for x in SENDERS if x not in blocked]); theirs = {k for k, x in self.true.items() if k[0] == "letter" and x["from"] == a}
            self.do(d, f"block {a}", f'do block "{a}" on', lambda k, f: k == ("block", a) or k in theirs, lambda b, x: {("block", a): {"n": 1}})
            for k in theirs: # one that the other two have just put into the inbox may go, or stay
                if any("inbox" in w for w in self.true[k]["where"]): self.true[k]["where"] = {ANY}; self.true[k]["junk"] = {ANY}
        elif what == "unblock" and blocked: a = r.choice(blocked); self.do(d, f"unblock {a}", f'do block "{a}" off', lambda k, f: k == ("block", a), lambda b, x: {("block", a): {"n": 0}})
        elif what == "rule" and own and len(rules) < 3:
            n, a, b = f"Rule{self.number()}", r.choice(SENDERS), v[r.choice(own)]["name"]
            self.do(d, f"{n}: {a} into {b}", f'do rule "{n}" {a} ana@example.org/{b}', lambda k, f: k == ("rule", n), lambda x, y: {("rule", n): {"n": 1, "what": a, "box": first(b)}})
        elif what == "rule-delete" and rules: k_ = r.choice(rules); self.do(d, f"delete {k_[1]}", f'do rule-delete "{k_[1]}"', lambda k, f: k == k_, lambda b, x: {k_: {"n": 0}})
        elif what == "rule-switch" and rules:
            k_ = r.choice(rules); on = not v[k_]["on"]; self.do(d, f"switch {k_[1]} {on}", f'do rule-switch "{k_[1]}" {"on" if on else "off"}', lambda k, f: k == k_, lambda b, x: {k_: {"on": on}})

    # Drafts are written as a person does it; what counts is every word
    def drafts(self, d):
        r = self.r; open_ = d.writing()
        w = f"w{self.number():03d}"
        if open_:
            what = r.choices(("type", "close", "send", "bin"), (5, 5, 2, 1))[0]; l = open_[0]; s = l["subject"]
            if s not in self.words: d.close(); return
            if what == "type":
                d.tell('click "Letter" text'); d.tell("key ctrl+end"); d.tell(f"type  {w}")
                if any(w in x["text"] for x in d.writing()): self.words[s][w] = (d, time.time())
                self.say(f"{d.name} types {w} in {s}")
            elif what == "close": d.close(); self.say(f"{d.name} closes {s}")
            elif what == "send":
                has = [x for x in self.words[s] if x in l["text"]]
                d.tell('click "To" text'); d.tell("type beka@example.org"); d.tell("key enter"); d.tell("key ctrl+enter")
                if until(lambda: not any(x["subject"] == s for x in d.writing()), 5, .2): self.ended.setdefault(s, []).append(("sent", has)); self.say(f"{d.name} sends {s} with {has}")
                else: self.say(f"{d.name} cannot send {s}"); d.a.shot(f"year-send-{self.seed}"); self.wrong(f"{s} is not sent: {d.writing()}")
            else:
                has = [x for x in self.words[s] if x in l["text"]]
                d.tell('click "Throw away" button'); d.tell("wait 200")
                if not d.writing(): self.ended.setdefault(s, []).append(("bin", has)); self.say(f"{d.name} throws {s} away with {has}")
            return
        v = self.look(d); mine = [k for k in v if k[0] == "draft" and k[1] in self.words]
        if mine and r.random() < .7:
            s = r.choice(mine)[1]; e = next((x for x in v.raw["emails"] if x["subject"] == s and "draft" in x["flags"]), None)
            if e: d.tell(f"draft {e['id']}"); d.tell("wait 400"); self.say(f"{d.name} opens {s}: {[x['text'] for x in d.writing()]}")
        elif len(mine) < 3:
            s = f"Draft {self.number()}"; d.tell("cmd compose"); d.tell("wait 250"); d.tell('click "Subject"'); d.tell(f"type {s}"); d.tell('click "Letter" text'); d.tell(f"type {w}")
            if any(x["subject"] == s and w in x["text"] for x in d.writing()): self.words[s] = {w: (d, time.time())}; self.say(f"{d.name} begins {s} with {w}")

    # What becomes of a computer
    def fate(self, d, what=None):
        what = what or self.r.choices(("cut", "slow", "kill", "quit"), (9, 2, 3, 3) if self.seed % 2 else (5, 2, 3, 3))[0]
        if what in ("cut", "slow"):
            if d.line.how == "on": d.line.set("cut" if what == "cut" else .15); self.say(f"{d.name}'s line: {d.line.how}")
            else: d.line.set("on"); self.say(f"{d.name}'s line is back")
            return
        if what == "start": d.start(False); until(lambda: d.a.json("rules") is not None and d.a.model("none")["boxes"], 10); time.sleep(.6); self.say(f"{d.name} is started"); return
        if what == "quit":
            self.say(f"{d.name} ends"); self.settle_words(d, 0)
            d.quit()
        else:
            held = here(d).held
            d.kill(); self.say(f"{d.name} is killed")
            for (key, f), (t, was) in self.fresh[d].items(): # the last moment may not be written yet, and what waits for its Undo is not done
                if time.time() - t < 1.2 or held: x = self.true.setdefault(key, {}); x[f] = x.get(f, set()) | ({was} if was is not None else {0} if f == "n" else set()); self.say(f"      perhaps not: {key} {f}: {x[f]}")
            self.settle_words(d, 2)
        self.undo[d], self.redo[d] = [], []
        if self.r.random() < .7: self.fate(d, "start")
    def settle_words(self, d, seconds_):
        for s, w in self.words.items():
            for x, (who, t) in list(w.items()):
                if who is d and time.time() - t < seconds_: del w[x]; self.say(f"      perhaps not: {x}")

    # ── The phone ──
    def phone(self):
        r, v = self.r, there(); self.unsent(self.desks[0]); self.unsent(self.desks[1])
        kind = r.choices(("mail", "box", "person", "event"), (9, 3, 4, 3))[0]
        getattr(self, "phone_" + kind)(v)
    def on_phone(self, what, mine, before, fn):
        try: said = fn()
        except RuntimeError as e: self.say(f"phone: {what}: {e}"); return
        for k in ("notCreated", "notUpdated", "notDestroyed"):
            if isinstance(said, dict) and said.get(k): self.say(f"phone: {what}: {said[k]}"); return
        self.acted("phone", what, before, there(), mine, before)
    def phone_mail(self, v):
        r = self.r; ls = self.letters(v)
        if not ls: return
        key = self.pick(ls); id_, is_ = v.ids[key][0], v[key]; one = lambda k, f: k == key
        set_ = lambda what, patch: self.on_phone(f"{what} {key[1]}", one, v, lambda: ana.ask("Email/set", ifInState=v.state, update={id_: patch}))
        what = r.choice(("star", "seen", "move", "move", "trash", "junk", "archive", "label"))
        def to(box, more={}):
            if box not in v.box: return
            old = {f"mailboxIds/{v.box[b]}": None for b in is_["where"] if b != box}
            if box != "junk" and "junk" in is_["where"]: more = {"keywords/$junk": None}
            set_(f"to {box}:", ({**old, f"mailboxIds/{v.box[box]}": True} if r.random() < .6 else {"mailboxIds": {v.box[box]: True}}) | more)
        if what in ("star", "seen"): k = {"star": "$flagged", "seen": "$seen"}[what]; set_(what, {f"keywords/{k}": None if is_[what] else True})
        elif what == "label": k = r.choice(("labwork", "labhome")); set_(k, {f"keywords/{k}": None if k in is_["labels"] else True})
        elif what == "move": to(r.choice(["inbox", *(k[1] for k in v if k[0] == "box")]))
        elif what == "junk": to("junk", {"keywords/$junk": True})
        elif what == "archive": to("archive")
        elif is_["where"] == {"trash"}: self.on_phone(f"destroys {key[1]}", one, v, lambda: ana.ask("Email/set", destroy=[id_]))
        else: to("trash")
    def phone_box(self, v):
        r = self.r; own = [k for k in v if k[0] == "box"]; what = r.choice(("new", "rename", "delete", "move"))
        if what == "new" or not own:
            n = f"Box{self.number()}"; self.on_phone(f"new mailbox {n}", lambda k, f: k == ("box", n), v, lambda: ana.ask("Mailbox/set", create={"x": {"name": n}})); return
        key = self.pick(own); i = v.box[key[1]]
        if what == "rename": self.renamed = True; n = f"{key[1]} p{self.number()}"; self.on_phone(f"renames {key[1]} {n}", lambda k, f: k == key, v, lambda: ana.ask("Mailbox/set", update={i: {"name": n}}))
        elif what == "move": p = r.choice([None, *(v.box[k[1]] for k in own if k != key and v[k]["parent"] != key[1])]); self.on_phone(f"moves {key[1]} into {p}", lambda k, f: k == key, v, lambda: ana.ask("Mailbox/set", update={i: {"parentId": p}}))
        else: # its letters go to the trash first, as phones do it
            ls = [v.ids[k][0] for k in self.letters(v) if key[1] in v[k]["where"]]
            def gone():
                if ls: ana.ask("Email/set", update={x: {"mailboxIds": {v.box["trash"]: True}} for x in ls})
                return ana.ask("Mailbox/set", destroy=[i])
            if any(v[k]["parent"] == key[1] for k in own): return
            self.on_phone(f"deletes {key[1]}", lambda k, f: k == key or (k[0] == "letter" and key[1] in v.get(k, {}).get("where", ())), v, gone)
    def phone_person(self, v):
        r = self.r; own, groups = [k for k in v if k[0] == "person"], [k for k in v if k[0] == "group"]; what = r.choice(("new", "phone", "notes", "photo", "delete", "group", "dav", "dav-new")); n = self.number()
        book = ask_all(("AddressBook/get", {"ids": None}))[0]["list"][0]["id"]
        card = lambda name, **more: {"@type": "Card", "version": "1.0", "uid": f"urn:uuid:{random.Random(name).getrandbits(128):032x}", "name": {"full": name}, "addressBookIds": {book: True}, **more}
        if what == "dav-new":
            p = f"Person{n}"; self.on_phone(f"new {p} by CardDAV", lambda k, f: k == ("person", p), v, lambda: dav("PUT", "card", f"{p}.vcf", vcard(p, n))); return
        if what == "new" or not own:
            p = f"Person{n}"; self.on_phone(f"new {p}", lambda k, f: k == ("person", p), v, lambda: ana.ask("ContactCard/set", create={"x": card(f"{p} Phone", emails={"e": {"address": f"{p.lower()}@example.net"}})})); return
        key = self.pick(own); i = v.ids[key][0]; one = lambda k, f: k == key; c = next(c for c in v.raw["cards"] if c["id"] == i)
        set_ = lambda w, patch: self.on_phone(f"{w} of {key[1]}", one, v, lambda: ana.ask("ContactCard/set", update={i: patch}))
        if what == "phone": set_(f"phone {n}", {"phones": {"p1": {"number": f"+99577{n:07d}"}}})
        elif what == "notes": set_(f"notes p{n}", {"notes": {"n1": {"note": f"p{n}"}}})
        elif what == "photo":
            k = r.choice([*COLOURS]); set_(f"photo {k}", {"media": {"m1": {"kind": "photo", "mediaType": "image/png", "uri": "data:image/png;base64," + base64.b64encode(open(f"{DIR}/{k}.png", "rb").read()).decode()}}})
            if v[key].get("n") and ("person", key[1]) in self.true: self.true[key]["photo"] = {ANY if x is True else x for x in self.true[key]["photo"]} if self.true[key]["photo"] != {True} else {k}
        elif what == "delete": self.on_phone(f"deletes {key[1]}", lambda k, f: k == key or (k[0] == "group" and f == "members"), v, lambda: ana.ask("ContactCard/set", destroy=[i]))
        elif what == "group" and len(groups) < 3: g = f"Group{n}"; self.on_phone(f"new {g} with {key[1]}", lambda k, f: k == ("group", g), v, lambda: ana.ask("ContactCard/set", create={"x": card(g, kind="group", members={c["uid"]: True})}))
        elif what == "dav":
            def change():
                href, tag, text = next(((h, t, x) for h, t, x in dav_all("card") if re.search(rf"^FN:{key[1]}\b", x, re.M)), (None,) * 3)
                if not href: raise RuntimeError("CardDAV does not know this one")
                text = re.sub(r"(?m)^NOTE.*\r?\n(?:[ \t].*\r?\n)*", "", text).replace("END:VCARD", f"NOTE:d{n}\r\nEND:VCARD")
                return dav("PUT", "card", href, text, tag)
            self.on_phone(f"notes d{n} of {key[1]} by CardDAV", one, v, change)
    def phone_event(self, v):
        r = self.r; own = [k for k in v if k[0] == "event"]; what = r.choice(("new", "title", "start", "delete", "dav", "dav-new")); n = self.number()
        cal = ask_all(("Calendar/get", {"ids": None}))[0]["list"][0]["id"]; t = START + r.randrange(20) * 86400
        if what == "dav-new":
            e = f"Event{n}"; self.on_phone(f"new {e} by CalDAV", lambda k, f: k == ("event", e), v, lambda: dav("PUT", "cal", f"{e}.ics", ics(e, t))); return
        if what == "new" or not own:
            e = f"Event{n}"; self.on_phone(f"new {e}", lambda k, f: k == ("event", e), v, lambda: ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {cal: True}, "title": f"{e} phone", "uid": f"p-{self.seed}-{e}", "start": stamp(t), "timeZone": "Asia/Tbilisi", "duration": "PT1H"}})); return
        key = self.pick(own); i = v.ids[key][0]; one = lambda k, f: k == key; set_ = lambda w, patch: self.on_phone(f"{w} of {key[1]}", one, v, lambda: ana.ask("CalendarEvent/set", update={i: patch}))
        if what == "title": set_(f"title p{n}", {"title": f"{key[1]} p{n}"})
        elif what == "start" and not v[key]["rule"]: set_("start", {"start": stamp(t)})
        elif what == "delete": self.on_phone(f"deletes {key[1]}", one, v, lambda: ana.ask("CalendarEvent/set", destroy=[i]))
        elif what == "dav" and not v[key]["rule"]:
            def change():
                href, tag, text = next(((h, t_, x) for h, t_, x in dav_all("cal") if re.search(rf"^SUMMARY:{key[1]}\b", x, re.M)), (None,) * 3)
                if not href: raise RuntimeError("CalDAV does not know this one")
                return dav("PUT", "cal", href, re.sub(r"(?m)^SUMMARY:.*$", f"SUMMARY:{key[1]} d{n}\r", text).replace("\r\r", "\r"), tag)
            self.on_phone(f"title d{n} of {key[1]} by CalDAV", one, v, change)

    # ── The quiet moment ──
    def wake(self):
        """What has slept long enough lies in the inbox again, as new; twelve seconds later at the latest"""
        for key, t in self.true.items():
            at = [x for x in t.get("until", ()) if type(x) is int and x]
            if not at or time.time() < min(at) - 1: continue
            asleep = {w for w in t["where"] if "snoozed" in w}
            t["where"] |= {w - {"snoozed"} | {"inbox"} for w in asleep}; t["seen"] |= {False}; t["until"] |= {0}
            if time.time() > max(at) + 12: t["where"] -= asleep; t["until"] = {0}
    def untrue(self, s):
        """What the server has beside the list"""
        self.wake(); out = []
        for key in sorted({*self.true, *(k for k in s if k[0] not in ("draft", "role"))}, key=str):
            if key[0] in NOT_THERE: continue
            t, x = self.true.get(key), s.get(key, {"n": 0})
            if t is None: out.append((key, "n", "nobody made it", x["n"])); continue
            if x["n"] not in t["n"] and ANY not in t["n"]: out.append((key, "n", t["n"], x["n"])); continue
            if not x["n"]: continue
            if key[0] == "letter" and len(x["where"]) > 1 and key not in self.copied: out.append((key, "where", "one mailbox", x["where"])); continue
            if key[0] == "letter" and x["junk"] != ("junk" in x["where"]): out.append((key, "junk", "only in spam", (x["junk"], x["where"])))
            for f, want in t.items():
                if f in ("n", "from", "junk") or ANY in want or (f == "until" and "snoozed" not in x["where"]): continue # what goes with the place has been looked at with it
                is_ = x.get(f)
                if f == "photo": want = {bool(w) for w in want}
                if is_ not in want and not (f in ("where", "members", "labels", "changed", "emails", "phones", "notes") and self.joined(f, is_, want)): out.append((key, f, want, is_))
        for key in s:
            if key[0] == "role" and s[key]["n"] > 1: out.append((key, "n", {1}, s[key]["n"]))
        for key, t in self.true.items():
            if key[0] == "block" and len(t["n"]) == 1 and (key[1] in s.script) != bool(min(t["n"])) and not any(k[0] == "rule" and key[1] in x["what"] for k, x in self.true.items()): out.append((key, "script", t["n"], s.script[:300]))
            if key[0] == "rule" and len(t["n"]) == 1 and (f'"{key[1]}"' in s.script) != bool(min(t["n"])): out.append((key, "script", t["n"], s.script[:300]))
        return out
    @staticmethod
    def joined(f, is_, want):
        """Two who met: labels, members and copies of both may be there. A letter that both moved lies in one mailbox"""
        sets = [w for w in want if type(w) is frozenset]
        return len(sets) > 1 and type(is_) is frozenset and is_ <= frozenset().union(*sets) and (f != "where" or any(len(w) > 1 for w in sets)) and (f != "where" or is_)
    def quiet(self):
        self.say("quiet")
        for d in self.desks: d.line.set("on")
        for d in self.desks:
            if not d.alive(): self.fate(d, "start")
        t = time.time(); last = [None]
        for d in self.desks: d.close()
        def rest():
            s = there(); v = [here(d) for d in self.desks]
            last[0] = {"list": self.untrue(s) + self.lost_words(s), **{d.name: differ(s, x) for d, x in zip(self.desks, v)}, "both": [y for y in differ(*v) if y[0][0] in NOT_THERE],
                       "rules": [(k, f, t_, v[0].get(k, {"n": 0}).get(f)) for k, x in self.true.items() if k[0] in NOT_THERE for f, t_ in x.items() if ANY not in t_ and (f == "n" or v[0].get(k)) and v[0].get(k, {"n": 0}).get(f) not in t_],
                       "waits": [(d.name, x.pending, x.held) for d, x in zip(self.desks, v) if x.pending or x.held]}
            return not any(last[0].values())
        ok = until(rest, 45, .25)
        given_up = [d.name for d in self.desks if "cannot tell whether it is still the same" in d.a.model("none")["accounts"][0]["error"]]
        if not ok and given_up and self.renamed and not any(x for k, x in last[0].items() if k != "list"): # an empty mailbox got another name on the phone meanwhile: then what was to go into it is not done, and that is said (663)
            ok = True; self.say(f"      {given_up} says that it has given something up: {last[0]['list']}")
        self.say(f"quiet after {time.time() - t:.1f} s: {'all the same' if ok else ''}")
        if not ok:
            for k, x in last[0].items():
                for y in x: self.wrong(f"{k}: {y}")
            for d in self.desks: self.say(f"      {d.name} says {d.a.model('none')['accounts'][0]['error']!r}"); self.log += ["        " + l for l in d.a.tail(1 << 20).split("\n") if " ops: " in l][-40:]
            time.sleep(20)
            if rest(): self.say("      (it comes right later)"); self.bad.append("LATE")
            else: self.say(f"      after 20 s more: { {k: x for k, x in last[0].items() if x} }")
            return False
        # From here on what is there is the truth, also where two values were allowed
        s = there(); v = here(self.desks[0]); old = self.true
        self.true = {k: {f: {x} for f, x in (y | ({"photo": v[k]["photo"]} if k[0] == "person" and k in v else {})).items() if f != "twins"} | ({"from": old[k]["from"]} if k[0] == "letter" else {}) for k, y in s.items() if k[0] not in ("draft", "role")}
        self.true |= {k: {f: {x} for f, x in y.items() if f != "twins"} for k, y in v.items() if k[0] in NOT_THERE}
        self.fresh = {d: {} for d in self.desks}; self.boxed = self.renamed = False
        return True
    def lost_words(self, s):
        """Every word is somewhere; what was sent arrived once, and what was thrown away is gone"""
        if not self.words: return []
        out, mails = [], [e for e in ana.emails(full=True) if (e["subject"] or "").startswith("Draft")]; came = [e for e in beka.emails(full=True) if (e["subject"] or "").startswith("Draft")]
        names = {b["id"]: b["role"] or b["name"] for b in s.raw["boxes"]}
        for sub, w in self.words.items():
            drafts = [desks.body(e) for e in mails if e["subject"] == sub and "$draft" in e["keywords"]]; all_ = " ".join(desks.body(e) for e in mails if e["subject"] == sub)
            sent = [desks.body(e) for e in came if e["subject"] == sub]; ended = self.ended.get(sub, []); gone = {x for how, has in ended if how == "bin" for x in has}
            lost = [x for x in w if x not in all_ and x not in gone]
            if lost: out.append((("draft", sub), "words", f"{sorted(w)}, ended {ended}", f"lost {lost}, there {all_!r}"))
            n = sum(how == "sent" for how, _ in ended)
            if len(sent) != n: out.append((("draft", sub), "arrived", n, sent))
            for how, has in ended:
                if how == "sent" and not any(all(x in b for x in has) for b in sent): out.append((("draft", sub), "sent with", has, sent))
            if n == 1 and len(ended) == 1 and len(w) == len(ended[0][1]): # it went out whole: then it lies in Sent, and nowhere as a draft
                lies = [(sorted(names.get(b, "?") for b in e["mailboxIds"]), "$draft" in e["keywords"], e["id"]) for e in mails if e["subject"] == sub]
                if [x[:2] for x in lies] != [(["sent"], False)]: out.append((("draft", sub), "after it was sent", "in Sent", lies))
            if not ended and len(drafts) > max(1, len({d for d, _ in w.values()})): out.append((("draft", sub), "versions", sorted(w), drafts))
        return out

def short(x): return "|".join(sorted(map(str, x))) if type(x) in (set, frozenset) else x

# ── By JMAP alone the server would only be seen through one door ─
def dav_home(kind):
    for user in ("ana", "ana%40example.org"):
        r = urllib.request.Request(f"{URL}/dav/{kind}/{user}/default/", method="PROPFIND", headers={"Depth": "0", "Authorization": ana.auth})
        try: urllib.request.urlopen(r).read(); return f"/dav/{kind}/{user}/default/"
        except urllib.error.HTTPError: pass
    raise RuntimeError(f"no {kind} by DAV")
homes = {}
def dav(method, kind, name, text="", tag=None, more={}):
    home = homes.get(kind) or homes.setdefault(kind, dav_home(kind))
    r = urllib.request.Request(URL + (name if name.startswith("/") else home + name), method=method, data=text.encode(), headers={"Authorization": ana.auth, "Content-Type": {"card": "text/vcard", "cal": "text/calendar"}[kind] + "; charset=utf-8", **({"If-Match": tag} if tag else {}), **more})
    try: return urllib.request.urlopen(r).read().decode()
    except urllib.error.HTTPError as e: raise RuntimeError(f"{e.code} {e.read()[:200]}") from None
def dav_all(kind):
    import html
    ns, what, data = {"card": ("carddav", "addressbook-query", "address-data"), "cal": ("caldav", "calendar-query", "calendar-data")}[kind]
    flt = '<c:filter><c:comp-filter name="VCALENDAR"/></c:filter>' if kind == "cal" else ""
    text = dav("REPORT", kind, "", f'<c:{what} xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:{ns}"><d:prop><d:getetag/><c:{data}/></d:prop>{flt}</c:{what}>', more={"Depth": "1", "Content-Type": "application/xml"})
    out = []
    for p in re.findall(r"<D:response>.*?</D:response>", text, re.S):
        h, t, x = re.search(r"<D:href>(.*?)</D:href>", p), re.search(r"<D:getetag>(.*?)</D:getetag>", p), re.search(rf"<\w+:{data}[^>]*>(.*?)</\w+:{data}>", p, re.S)
        if h and x: out.append((h[1], t and html.unescape(t[1]), html.unescape(x[1].replace("<![CDATA[", "").replace("]]>", ""))))
    return out
def vcard(p, n): return f"BEGIN:VCARD\r\nVERSION:3.0\r\nUID:dav-{p}\r\nFN:{p} Dav\r\nN:Dav;{p};;;\r\nEMAIL;TYPE=HOME:{p.lower()}@example.net\r\nTEL;TYPE=CELL:+99555{n:07d}\r\nEND:VCARD\r\n"
def ics(e, t): return f"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//phone//EN\r\nBEGIN:VEVENT\r\nUID:dav-{e}\r\nDTSTAMP:20270101T000000Z\r\nDTSTART:{datetime.datetime.fromtimestamp(t, utc):%Y%m%dT%H%M%SZ}\r\nDTEND:{datetime.datetime.fromtimestamp(t + 3600, utc):%Y%m%dT%H%M%SZ}\r\nSUMMARY:{e} dav\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"

# ── A session ───────────────────────────────────────────────────
A = B = None
born_ = [0]
def two(): # new ones when the last year has ended badly
    global A, B
    for d in (A, B):
        if d and d.alive(): d.kill()
    born_[0] += 1; A, B = Desk(f"left{born_[0]}"), Desk(f"right{born_[0]}")
def emptied():
    """The next year begins with nothing"""
    for d in (A, B):
        d.line.set("on")
        if not d.alive(): d.start()
        d.close(); v = here(d)
        for k in v:
            if k[0] == "rule": d.tell(f'do rule-delete "{k[1]}"')
            if k[0] == "block": d.tell(f'do block "{k[1]}" off')
        d.quiet()
    v = there()
    for m, ids in (("Email", [e["id"] for e in ana.emails()]), ("ContactCard", [c["id"] for c in v.raw["cards"]]), ("CalendarEvent", [e["id"] for e in v.raw["events"]])):
        if ids: ana.ask(f"{m}/set", destroy=ids)
    own = {b["id"]: b for b in v.raw["boxes"] if first(b["name"]).startswith("Box")}
    while own: # the innermost first
        i = next(i for i in own if not any(b["parentId"] == i for b in own.values())); ana.ask("Mailbox/set", destroy=[i], onDestroyRemoveEmails=True); del own[i]
    ids = [e["id"] for e in beka.emails()]
    if ids: beka.ask("Email/set", destroy=ids)
    if not until(lambda: not any(k[0] != "role" for d in (A, B) for k in here(d)), 40): return note(f"not empty: {[k for d in (A, B) for k in here(d) if k[0] != 'role']}")
    for d in (A, B): d.quiet()
    script = lambda: next((x for x in (there().script,) if "Rule" in x or "@example.net" in x), "")
    return check(until(lambda: not script(), 10), "rules and blocked senders that both computers have deleted are gone from the server too", (script(), A.a.json("rules"), B.a.json("rules")))
def year(seed, rounds, steps):
    if not A or not emptied(): two()
    y = Year(seed, A, B); y.t = time.time(); ok = False
    for d in (A, B):
        for l in ("labwork", "labhome"):
            if not any(x["name"] == l for x in d.a.model("none")["labels"]): d.tell(f'do label-new "{l}"')
    try:
        for i in range(4): y.arrives()
        ok = y.quiet()
        for i in range(rounds):
            if not ok: break
            for _ in range(steps):
                y.step()
                if y.bad: break
                time.sleep(y.r.choice((0, 0, .05, .3, 1)))
            ok = y.quiet() and not y.bad
    except (EOFError, BrokenPipeError, TimeoutError) as e: y.wrong(f"the program ended: {e}")
    except Exception as e: y.wrong(f"the test: {type(e).__name__} {e}"); traceback.print_exc(limit=-4)
    os.makedirs(os.environ["SHOTS"], exist_ok=True)
    with open(f"{os.environ['SHOTS']}/year-{seed}.log", "w") as f: f.write("\n".join(y.log) + "\n")
    print(f"    seed {seed}: {'good' if not y.bad else 'BAD'}, {len(y.log)} lines, {time.time() - y.t:.0f} s", flush=True)
    if not check(not y.bad, f"seed {seed}: list, server and both programs say the same", y.bad[:4]): two()
@test("1025", "1032")
def the_first_day():
    """Both computers are new and without a line. Each archives a letter, puts one to sleep and blocks a sender: afterwards there is one Archive and one Snoozed, and both senders are blocked"""
    two()
    for i in range(4): deliver("ana", f"Letter first{i}")
    until(lambda: all(len([k for k in here(d) if k[0] == "letter"]) == 4 for d in (A, B)), 30)
    for i, d in enumerate((A, B)): d.line.set("cut"); d.tell(f'do archive "Letter first{i}"'); d.tell(f'do snooze "Letter first{i + 2}" 900000'); d.tell(f'do block "{SENDERS[i]}" on')
    time.sleep(1)
    for d in (A, B): d.line.set("on")
    for d in (A, B): d.quiet(60)
    want = [{"archive"}, {"archive"}, {"snoozed"}, {"snoozed"}]
    got = lambda: [([set(s["letter", f"Letter first{i}"]["where"]) for i in range(4)], [s.get(("role", r), {}).get("n") for r in ("archive", "snoozed")]) for s in (there(), here(A), here(B))]
    until(lambda: all(g == (want, [1, 1]) for g in got()), 30); check(all(g == (want, [1, 1]) for g in got()), "one Archive, one Snoozed, and every letter in its own", got())
    both = lambda: [[a for a in SENDERS if a in x] for x in (there().script, *([k[1] for k in here(d) if k[0] == "block"] for d in (A, B)))]
    until(lambda: both() == [SENDERS[:2]] * 3, 20); check(both() == [SENDERS[:2]] * 3, "and both senders are blocked, on the server and on both", both())

@test("1020")
def a_year():
    import struct, zlib
    chunk = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
    for name, tone in COLOURS.items():
        with open(f"{DIR}/{name}.png", "wb") as f: f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 320, 384, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress((b"\0" + bytes(tone) * 320) * 384)) + chunk(b"IEND", b""))
    for seed in seeds if given else part(seeds): year(seed, rounds, steps)

@test("1020", "1021", "1022", "1028", "1030", "1035")
def people_meet():
    """The same few letters, one computer without a line or a moment late, and what the other ones did meanwhile"""
    if not A or not emptied(): two()
    def came(*names):
        for s in names: deliver("ana", s)
        until(lambda: all(("letter", s) in here(d) for d in (A, B) for s in names), 30); time.sleep(.6)
    def box(name): i = ana.ask("Mailbox/set", create={"x": {"name": name}})["created"]["x"]["id"]; until(lambda: all(("box", name) in here(d) for d in (A, B)), 20); return i
    def phone(s, **patch): v = there(); r = ana.ask("Email/set", update={v.ids["letter", s][0]: {k.replace("__", "/"): x for k, x in patch.items()}}); assert not r.get("notUpdated"), r
    def back(*d_):
        for d in d_ or (A, B): d.line.set("on"); d.quiet(40)
    def lies(s, what, **want):
        got = lambda: [{f: (x.get(("letter", s)) or {}).get(f) for f in want} for x in (there(), here(A), here(B))]
        want = {f: frozenset({x}) if f == "where" else x for f, x in want.items()}; until(lambda: all(g == want for g in got()), 25)
        check(all(g == want for g in got()), what, (want, got()))
    came("Letter filed", "Letter spam", "Letter undone", "Letter put off", "Letter sleeps"); work = box("BoxWork")
    # Put to spam, or to sleep, without a line; the phone has filed it meanwhile. There it stays, and nothing says spam
    A.tell('do snooze "Letter sleeps" 14'); A.tell('do seen "Letter sleeps" on'); t = time.time(); A.quiet(); lies("Letter sleeps", "it sleeps", where="snoozed")
    A.line.set("cut"); A.tell('do junk "Letter filed" on'); A.tell('do snooze "Letter put off" 90000'); A.tell('do archive "Letter spam"')
    phone("Letter filed", mailboxIds={work: True}); phone("Letter put off", mailboxIds={work: True}); phone("Letter spam", mailboxIds={there().box["junk"]: True}, **{"keywords__$junk": True})
    # What slept wakes on the one that has a line, is read and filed there; the other one wakes it when it comes back
    becomes(lambda: there()["letter", "Letter sleeps"]["where"] == {"inbox"}, "it wakes on one computer", 40)
    v = there(); ana.ask("Email/set", update={v.ids["letter", "Letter sleeps"][0]: {"mailboxIds": {work: True}, "keywords/$seen": True}})
    time.sleep(max(0, t + 18 - time.time())); back()
    lies("Letter filed", "put to spam too late: it stays where it was filed, and is no spam", where="BoxWork", junk=False)
    lies("Letter spam", "archived without a line, and called spam on the phone meanwhile: out of the spam, and not half", where="archive", junk=False)
    lies("Letter put off", "put to sleep too late: it stays where it was filed", where="BoxWork")
    lies("Letter sleeps", "woken again too late: it stays where it was filed, and read", where="BoxWork", seen=True)
    check(not [k for e in there().raw["mails"] if e["subject"] == "Letter put off" for k in e["keywords"] if "snooze" in k], "without a time to wake")
    # Deleted here, taken out of the trash by the phone, and then Undo here
    A.tell('do trash "Letter undone"'); A.quiet(); lies("Letter undone", "deleted", where="trash"); phone("Letter undone", mailboxIds={work: True}); lies("Letter undone", "taken out of the trash", where="BoxWork")
    A.tell("cmd undo"); time.sleep(.5); back(); lies("Letter undone", "Undo after somebody has moved it on: it lies in one mailbox", where="BoxWork")
    # A mailbox is deleted, and one of its letters taken out of the trash at once, while the deletion waits for its Undo (1028)
    box("BoxOld"); phone("Letter undone", mailboxIds={there().box["BoxOld"]: True}); lies("Letter undone", "in a mailbox that is to go", where="BoxOld")
    A.tell('do box-delete "ana@example.org/BoxOld"'); A.tell('do move "Letter undone" ana@example.org/Inbox'); until(lambda: not here(A).held, 30); A.quiet(); lies("Letter undone", "taken out of the trash just after its mailbox was deleted", where="inbox")
    check(("box", "BoxOld") not in there(), "and the mailbox is gone")
    # It gets another name on the phone while the deletion waits, and then Undo here (1030)
    old = box("BoxName"); A.tell('do box-delete "ana@example.org/BoxName"'); ana.ask("Mailbox/set", update={old: {"name": "BoxName new"}}); until(lambda: here(B).get(("box", "BoxName"), {}).get("name") == "BoxName new", 20); time.sleep(1); A.tell("cmd undo"); time.sleep(.5)
    check(here(A).get(("box", "BoxName"), {}).get("name") == "BoxName new", "Undo brings a mailbox back as it is called by now", here(A).get(("box", "BoxName")))
    # Another one is put into it on the phone while the deletion waits: the server refuses to delete it, and so it is shown again (1035)
    holds = box("BoxHolds"); inner = box("BoxInner"); A.tell('do box-delete "ana@example.org/BoxHolds"'); ana.ask("Mailbox/set", update={inner: {"parentId": holds}}); until(lambda: not here(A).held, 30); A.quiet()
    until(lambda: not differ(there(), here(A)), 15); check(("box", "BoxHolds") in here(A) and not differ(there(), here(A)), "a mailbox that the server did not delete is shown again", differ(there(), here(A)))
    # A mailbox is deleted here and there, and then Undo here
    gone = box("BoxGone"); A.tell('do box-delete "ana@example.org/BoxGone"'); ana.ask("Mailbox/set", destroy=[gone]); until(lambda: ("box", "BoxGone") not in here(B), 20); time.sleep(1); A.tell("cmd undo"); time.sleep(.5)
    check(("box", "BoxGone") not in here(A) or ("box", "BoxGone") in there(), "no mailbox that only one window has", [k for k in here(A) if k[0] == "box"])

@test("1023", "1024", "1029")
def one_person_twice():
    """Somebody who was made here and on the phone, by JMAP and by CardDAV: joined, and taken apart again by Undo; and a new name, and the old one again"""
    if not A or not emptied(): two()
    A.tell('do contact-new "PersonA First" persona@example.net'); A.quiet(); dav("PUT", "card", "PersonB.vcf", vcard("PersonB", 25)); dav("PUT", "card", "PersonC.vcf", vcard("PersonC", 26))
    who = lambda s: {k[1]: (s[k]["name"], s[k]["emails"], s[k]["phones"]) for k in s if k[0] == "person"}
    alike = lambda n: until(lambda: who(there()) == who(here(A)) == who(here(B)) and len(who(here(B))) == n, 20) and who(there())
    apart = alike(3); check(apart, "three on the server and both computers", (who(there()), who(here(A)), who(here(B)))); time.sleep(.5)
    for one, other in (("PersonB Dav", "PersonA First"), ("PersonA First", "PersonC Dav")):
        B.tell(f'do contact-merge "{one}" {other}'); time.sleep(1); B.quiet(); is_ = alike(2)
        check(is_ and is_[first(one)][1] == apart[first(one)][1] | apart[first(other)][1], f"{one} and {other} are one, with both addresses", (who(there()), B.a.model("none")["accounts"][0]["error"]))
        B.tell("cmd undo"); time.sleep(1); B.quiet(); check(alike(3) == apart, "Undo makes two of them again", (who(there()), who(here(B)), apart))
    # Joined without a line and taken back, and the one that was to stay is deleted on the phone meanwhile: the other one is there, once (1029)
    B.line.set("cut"); B.tell('do contact-merge "PersonC Dav" PersonA First'); B.tell("cmd undo"); v = there(); ana.ask("ContactCard/set", destroy=v.ids["person", "PersonC"]); B.line.set("on"); B.quiet(40)
    until(lambda: not differ(there(), here(B)), 20); check(set(who(there())) == {"PersonA", "PersonB"} and not differ(there(), here(B)), "the one that was not deleted is there once", (who(there()), differ(there(), here(B)))); apart = who(there())
    for i in range(2): # the second time the server has put the parts of the name in order
        B.tell('do contact-rename "PersonB Dav" PersonB Married'); time.sleep(1); B.quiet(); check((alike(2) or {}).get("PersonB", " ")[0] == "PersonB Married", "a new name", who(there()))
        B.tell("cmd undo"); time.sleep(1); B.quiet(); check(alike(2) == apart, "and by Undo the old one", (who(there()), who(here(B))))

@test("1033")
def begun_there():
    """A draft begun on one computer goes out from the other one, as it is and after another word: afterwards it is a draft nowhere"""
    if not A or not emptied(): two()
    for i in range(4):
        s, (d, o) = f"Draft here{i}", ((A, B), (B, A))[i % 2]
        for c in ("cmd compose", "wait 250", 'click "Subject"', f"type {s}", 'click "Letter" text', f"type begun{i}"): d.tell(c)
        d.close(); d.quiet(); becomes(lambda: o.a.emails(s), f"{o.name} hears of it", 20); time.sleep(.5)
        o.tell(f"draft {o.a.emails(s)[-1]['id']}"); becomes(lambda: any(f"begun{i}" in x["text"] for x in o.writing()), "it opens there")
        if i > 1: o.front(f" more{i}")
        o.tell('click "To" text'); o.tell("type beka@example.org"); o.tell("key enter"); o.tell("key ctrl+enter")
        becomes(lambda: beka.email(s), "it arrives", 20); o.quiet(); d.quiet()
        names = {b["id"]: b["role"] or b["name"] for b in ana.boxes()}; lies = lambda: sorted(([names.get(b, "?") for b in e["mailboxIds"]], "$draft" in e["keywords"]) for e in ana.emails(s))
        same(lies, [(["sent"], False)], f"{'with another word' if i > 1 else 'as it was'}: it lies in Sent, and nowhere as a draft", 20)

@test("1036")
def gone_at_once():
    """Made here, and deleted on the phone before this computer has heard anything of it: the server says nothing of that any more, and still it goes here"""
    if not A or not emptied(): two()
    for i in range(16):
        n = f"PersonQ{i}" if i % 2 else f"EventQ{i}"; key, type_ = (("person", n), "ContactCard") if i % 2 else (("event", n), "CalendarEvent")
        A.a.p.stdin.write((f'do contact-new "{n} First" {n.lower()}@example.net\n' if i % 2 else f'do event-new "{n} a" {START} 60 -\n').encode())
        # as fast as it goes, or the program has asked already
        for _ in range(400):
            got = [c["id"] for c in ana.ask(f"{type_}/get", ids=None)["list"] if n in json.dumps(c)]
            if got: ana.ask(f"{type_}/set", destroy=got); break
        until(lambda: A.a.line(5) is not None, 5)
    A.quiet(); until(lambda: not differ(there(), here(A)), 15); check(not differ(there(), here(A)), "what was deleted at once is not here either", differ(there(), here(A)))

given, words = [int(x) for x in sys.argv[1:] if x.isdigit()], [x for x in sys.argv[1:] if not x.isdigit()]
seeds = range(given[0], given[0] + (given[1] if len(given) > 1 else 1)) if given else GATE
rounds, steps = (given[2:] + [5, 16][len(given[2:]):]) if given else (5, 16)
if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__" and (t[0] is a_year if given else not words or any(w in t[0].__name__ for w in words))]
    code = kit.run([])
    for d in (A, B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
