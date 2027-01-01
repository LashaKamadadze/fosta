#!/usr/bin/env python3
"""The rules of answers_weigh (src/mail/jmap_net.c), asked of every answer in traces of real servers: which would count as none? weigh.py TRACE..."""
import json, sys, collections
bad, seen = collections.Counter(), collections.Counter(); show = {}
texts = lambda v: isinstance(v, list) and all(isinstance(x, str) and x for x in v)
def each(asked, got, yes, no, made, aslist):
    done, nope = got.get(yes), got.get(no)
    if nope is not None and not isinstance(nope, dict): return f"{no} is no map"
    if done is not None and not (texts(done) if aslist else isinstance(done, dict)): return f"{yes} is {done!r}"[:80]
    for k in asked or []:
        b = (nope or {}).get(k); i = None if aslist else (done or {}).get(k, "-")
        if b is not None: ok = isinstance(b, dict)
        elif aslist: ok = k in (done or [])
        elif made: ok = isinstance(i, dict) and isinstance(i.get("id"), str)
        else: ok = i is None or isinstance(i, dict)
        if not ok: return f"{yes}/{no} does not name what was asked"
def ids_asked(args, responses):
    if isinstance(args.get("ids"), list): return args["ids"]
    ref = args.get("#ids")
    if not ref or "/" in ref["path"][1:]: return None
    for r in responses:
        if r[2] == ref["resultOf"] and texts(r[1].get(ref["path"][1:])): return r[1][ref["path"][1:]]
def whole(name, got, call, responses):
    was, args = call[0], call[1]; verb = name.split("/")[-1]; same = was == name
    if "accountId" in got and got["accountId"] != args.get("accountId"): return "another account"
    if verb == "get":
        l, n = got.get("list"), got.get("notFound")
        if not isinstance(l, list): return "no list"
        if n is not None and not texts(n): return "notFound is no list of names"
        ids = ids_asked(args, responses) if same else None
        for x in l:
            if not isinstance(x, dict) or ("id" in x and not isinstance(x["id"], str)): return "a thing without an id"
            if ids is not None and x.get("id") not in ids: return "gives what was not asked for"
    elif verb == "query": return None if texts(got.get("ids")) else "ids"
    elif verb == "changes": return None if isinstance(got.get("newState"), str) and all(texts(got.get(k)) for k in ("created", "updated", "destroyed")) else "changes"
    elif verb == "import": return each(args.get("emails"), got, "created", "notCreated", True, False)
    elif verb in ("set", "copy"):
        a = args if same else {}
        return each(a.get("create"), got, "created", "notCreated", True, False) or each(a.get("update"), got, "updated", "notUpdated", False, False) or each(a.get("destroy"), got, "destroyed", "notDestroyed", False, True)
for f in sys.argv[1:]:
    asked = {}
    for line in open(f, errors="replace"):
        p = line.split(" ", 3)
        if len(p) < 4: continue
        if p[2] == ">" and "methodCalls" in p[3]:
            try: asked[p[0]] = json.loads(p[3][p[3].index("{"):])["methodCalls"]
            except ValueError: seen["(cut off, not weighed)"] += 1
        elif p[2] == "<" and p[0] in asked and "methodResponses" in p[3]:
            try: rs = json.loads(p[3][p[3].index("{"):])["methodResponses"]
            except ValueError: seen["(cut off, not weighed)"] += 1; continue
            for r in rs:
                if r[0] == "error": continue
                call = asked[p[0]][int(r[2])]; seen[r[0]] += 1; why = whole(r[0], r[1], call, rs)
                if why: bad[r[0], why] += 1; show.setdefault((r[0], why), (f, json.dumps(call)[:400], json.dumps(r)[:600]))
print(f"{sum(seen.values())} answers:", ", ".join(f"{k} {n}" for k, n in sorted(seen.items())))
for k, n in bad.most_common(): print("NONE", n, *k, *show[k], sep="\n    ")
