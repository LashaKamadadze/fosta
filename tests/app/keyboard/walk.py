"""Drives the program through its views with the Tab key and says what cannot be
reached, what gives no sign of having the focus, and what has no name. See run.sh."""
import os, re, shutil, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor

B = sys.argv[1]
ONLY = sys.argv[2:]
HERE = os.path.dirname(os.path.abspath(__file__))
FILES = os.path.realpath(os.path.join(HERE, "../files"))
DOC = os.path.join(HERE, "../../../docs/keyboard.md")
OPERABLE = {"button", "link", "checkbox", "switch", "radio", "chip", "combobox", "slider", "text", "password", "splitter", "tab", "row",
            "listitem", "treeitem", "cell", "option", "token", "event", "card", "file"}

# name: how to get there, how many Tabs at most, and what the arrow keys reach
# there (roles; each was tried by hand or stands in the source as said).
LIST = ("listitem",)
CAL = ("event", "cell", "listitem")
TREE = 45  # more than the sidebar of the demo has rows
OPEN = ["key j", "key o", "wait 800"]
FOUND = ["key /", "wait 200", "type has:attachment ", "wait 300", "key enter", "wait 600", "key down", "key enter", "wait 1200"]
SET = ["key ctrl+,", "wait 300"]
PAGES = ["General", "Look", "Accounts", "Writing", "Reading", "Notifications", "Rules", "Labels", "Templates", "Automatic reply", "Shortcuts", "Privacy", "About"]
VIEWS = [
    ("Mail, three columns", [], 75, LIST, {}),
    ("Mail, narrow window", ["wait 100"], 14, LIST, {"size": "420x800"}),
    ("Menu of a letter", ["key j", "key menu", "wait 300"], 0, ("menuitem",), {}),
    ("Search", ["key /", "wait 200", "type from:nino", "wait 500"], 12, LIST, {}),
    ("All commands", ["key ctrl+k", "wait 300"], 3, LIST + ("option",), {}),
    ("Shortcuts", ["key ?", "wait 300"], 5, (), {}),
    ("A letter", ["key j"] + OPEN, 60, LIST, {}),
    ("A letter with a file", FOUND, 60, LIST, {}),
    ("A newsletter", ["key j"] * 6 + OPEN, 60, LIST, {}),
    ("Find in the letter", OPEN + ["key ctrl+f", "wait 300"], 45, LIST, {}),
    ("Headers and source", OPEN + ["key ctrl+u", "wait 500"], 8, (), {}),
    ("Print", OPEN + ["key ctrl+p", "wait 900"], 12, (), {}),
    ("A picture from a letter", FOUND + ["scroll 1000 600 0 4000", "wait 400", "click \"the view.png\"", "wait 900"], 8, (), {}),
    ("Move to", ["key j", "key v", "wait 300"], 3, LIST + ("button", "option"), {}),
    ("Snooze", ["key j", "key b", "wait 400"], 3, LIST + ("button", "option"), {}),
    ("Snooze, pick a date", ["key j", "key b", "wait 400", "key up", "key enter", "wait 400"], 45, LIST + ("button",), {}),
    ("The day beside the mail", ["key ctrl+shift+\\", "wait 500"], 75, CAL, {}),
    ("The day over the letter", OPEN + ["key ctrl+shift+\\", "wait 500"], 75, CAL, {"size": "1000x900"}),
    ("Its small month", ["key ctrl+shift+\\", "wait 500", "key shift+tab shift+tab", "key enter", "wait 300"], 8, ("button",), {}),
    ("Event about a letter", ["key j", "cmd letter-event", "wait 500"], 32, (), {}),
    ("Letter in its own window", OPEN + ["key shift+o", "wait 900"], 40, LIST, {}),
    ("Composer", ["key c", "wait 500"], 50, LIST + ("token",), {}),
    ("Composer, reply", ["key j", "key r", "wait 700"], 50, LIST + ("token",), {}),
    ("Composer in its own window", ["key c", "wait 500", "click \"Open in a new window\"", "wait 700"], 40, ("token",), {}),
    ("Emoji", ["key c", "wait 500", "key ctrl+.", "wait 400"], 4, ("emoji",), {}),
    ("Before sending", ["key c", "wait 500", "type nino", "wait 300", "key enter", "key ctrl+enter", "wait 500"], 8, (), {}),
    ("Calendar, week", ["key ctrl+2", "wait 400"], 90, CAL, {}),
    ("Calendar, month", ["key ctrl+2", "wait 400", "key m", "wait 400"], 90, CAL, {}),
    ("Calendar, agenda", ["key ctrl+2", "wait 400", "key a", "wait 400"], 60, CAL, {}),
    ("Event card", ["key ctrl+2", "wait 400", "key down", "key down", "key enter", "wait 400"], 14, (), {}),
    ("New event, quick", ["key ctrl+2", "wait 400", "key c", "wait 400"], 8, (), {}),
    ("Event editor", ["key ctrl+shift+e", "wait 500"], 28, (), {}),
    ("Contacts", ["key ctrl+3", "wait 400"], 60, LIST + ("slider",), {}),
    ("Contact editor", ["key ctrl+shift+c", "wait 500"], 28, (), {}),
    ("Photo of a contact", ["key ctrl+shift+c", "wait 500", f"drop \"Choose a photo\" button {FILES}/../../data/photo/text.png", "wait 900"], 8, (), {}),
    ("Names in an unknown character set", ["key ctrl+3", "wait 400", f"drop 700 500 {FILES}/czech.vcf", "wait 900"], 8, (), {}),
] + [("Settings, " + p, SET + ["key down"] * i + ["wait 200"], 60, ("tab",), {}) for i, p in enumerate(PAGES)] + [
    ("Adding an account", SET + ["click \"Accounts\" tab", "wait 200", "click \"Add an account\"", "wait 500"], 10, (), {}),
    ("Lock screen", SET + ["click \"Privacy\" tab", "click \"Set a passphrase\"", "type correct horse", "key tab", "type correct horse", "key enter",
                           "expect \"Lock now\"", "click \"Lock now\"", "expect \"Unlock\"", "wait 300"], 5, (), {}),
    ("First welcome", ["expect \"Welcome to Fosta\"", "wait 300"], 8, (), {"demo": False}),
    ("First welcome, by hand", ["expect \"Welcome to Fosta\"", "type ana@example.invalid", "wait 400",
                                "click \"Set up by hand\"", "expect \"Server\"", "wait 300"], 12, (), {"demo": False}),
]


# The same day as for the scripts of the gate (gate.py, one_day): the letters of the demo lie around the hour, its events around the day
os.environ["TZ"] = "Asia/Tbilisi"; time.tzset()
CLOCK = os.environ | {"LD_PRELOAD": os.path.abspath(f"{B}/clock.so"), "GATE_SHIFT": str(int(time.mktime((2026, 12, 25, 10, 30, 0, 0, 0, -1)) - time.time()))}


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        rows = [line.rstrip("\n").split("\t") for line in f]
    focus = dict(zip(("id", "seen", "marks", "typing", "stop", "menu", "role", "name", "on", "entry"), rows[0][1:] + [""] * 10))
    nodes = [dict(zip(("id", "stop", "rect", "role", "off", "name"), r[1:] + [""] * 6)) for r in rows[1:]]
    for n in nodes:
        n["rect"] = [float(x) for x in n["rect"].split(",")]
        n["sub"], n["off"] = n["off"] == "sub", "" if n["off"] == "sub" else n["off"]
        n["entry"] = f"{n['id']}@{n['rect'][0]:.0f}"  # two of one name are two
    return focus, nodes


def holds(a, b):
    return b[0] >= a[0] - 1 and b[1] >= a[1] - 1 and b[0] + b[2] <= a[0] + a[2] + 1 and b[1] + b[3] <= a[1] + a[3] + 1


def run(view, keys):
    """The view, then the keys: what every step shows, or the words of what went wrong."""
    _, way, _, _, extra = view
    d = tempfile.mkdtemp(prefix="fosta-walk-")
    try:
        lines = ["wait 500"] + way + ["wait 200", f"shot {d}/000.keys"]
        for i, key in enumerate(keys, 1):
            lines += [f"key {key}", "wait 40", f"shot {d}/{i:03d}.keys"]
        with open(f"{d}/script.txt", "w") as f:
            f.write("\n".join(lines) + "\nquit\n")
        args = [f"{B}/walker"] + (["--demo"] if extra.get("demo", True) else []) + ["--headless", f"{d}/script.txt", "--size", extra.get("size", "1440x900")]
        p = subprocess.run(args, capture_output=True, text=True, timeout=170, env=CLOCK)
        steps = [read(f"{d}/{f}") for f in sorted(os.listdir(d)) if f.endswith(".keys")]
        return "could not be walked: " + (p.stdout + p.stderr).strip()[-160:] if not steps or p.returncode else steps
    finally:
        shutil.rmtree(d, ignore_errors=True)


def walk(view):
    name, _, most, arrows, _ = view
    steps = run(view, ["tab"] * most)
    if isinstance(steps, str):
        return name, 0, [steps]
    if steps[0][0]["menu"] == "1":
        return walk_menu(view)
    # A tree is one stop: whether the arrows walk its rows is tried, up to the first and down to the last
    rows, bad = set(), []
    at = next((i for i, (f, _) in enumerate(steps) if f["role"] == "treeitem"), None)
    if at is not None:
        more = run(view, ["tab"] * at + ["up"] * TREE + ["down"] * TREE)
        if isinstance(more, str):
            bad = [more]
        else:
            for f, _ in more[at:]:
                rows.add(f["id"])
                if f["marks"] == "0":
                    bad.append(f"nothing shows that {f['role']} “{f['name']}” has the focus")
    stops, wrong = judge(steps, most, arrows, rows)
    if any(w.startswith("not with Tab") for w in wrong):  # in a letter Tab goes from field to field, past the buttons: Shift+Tab goes to those
        back = run(view, ["shift+tab"] * most)
        if isinstance(back, str):
            return name, stops, [back]
        stops, wrong = judge(steps, most, arrows, rows | {f["id"] for f, _ in back})
    return name, stops, list(dict.fromkeys(bad + wrong))


def walk_menu(view):
    """A menu: the arrows go over all that can be taken, and into each menu within it, which has to open and bring something"""
    name = view[0]
    takes = lambda nodes: [n for n in nodes if n["role"] == "menuitem" and not n["off"]]
    first = run(view, [])
    wanted = takes(first[0][1])
    steps = run(view, ["down"] * (len(wanted) + 1))
    if isinstance(steps, str):
        return name, 0, [steps]
    on = [f["entry"] for f, _ in steps]
    bad, inner = [f"no arrow comes to “{w['name']}”" for w in wanted if w["entry"] not in on], 0
    if not wanted:
        bad.append("an empty menu")
    outer = {w["entry"] for w in wanted}
    for w in wanted:
        if not w["sub"] or w["entry"] not in on:
            continue
        way = ["down"] * on.index(w["entry"]) + ["right"]
        inside = run(view, way)
        more = [n for n in takes(inside[-1][1]) if n["entry"] not in outer] if not isinstance(inside, str) else []
        if not more:
            bad.append(f"the menu of “{w['name']}” does not open")
            continue
        bad += [f"“{m['name']}” has a menu as well: nobody walks that yet" for m in more if m["sub"]]
        deep = run(view, way + ["down"] * len(more))
        reached = {f["entry"] for f, _ in deep} if not isinstance(deep, str) else set()
        inner += len(more)
        bad += [f"no arrow comes to “{w['name']}”, “{m['name']}”" for m in more if m["entry"] not in reached]
    return name, len(wanted) + inner, bad


def judge(steps, most, arrows, rows):
    seen, order, bad = set(), [], []
    round_ = False
    for i, (f, _) in enumerate(steps):
        what = f"{f['role'] or 'something'} “{f['name']}”" if f["name"] else f["role"] or "something without a name"
        if f["id"] == "0":
            continue
        if f["id"] in seen and len(order) > 1:
            round_ = True
            break
        if f["id"] in seen:
            continue
        seen.add(f["id"])
        order.append(f)
        if i and f["stop"] == "0" and not f["role"]:
            bad.append("the focus lands on something that vanishes")
        elif i and f["marks"] == "0" and f["typing"] == "0" and f["role"] != "splitter":  # that one becomes a thick line
            bad.append(f"nothing shows that {what} has the focus")
        if f["role"] and not f["name"]:
            bad.append(f"no name for a {f['role']}")
    if os.environ.get("STOPS"):
        print("\n".join(f"    {f['role'] or '?'} “{f['name']}”" for f in order), flush=True)
    bars = [n["rect"] for _, nodes in steps for n in nodes if n["role"] == "tablist" and n["id"] in seen]
    radios = [n["rect"] for _, nodes in steps for n in nodes if n["role"] == "radio" and n["id"] in seen]
    groups = [n["rect"] for _, nodes in steps for n in nodes if n["role"] == "group" and any(holds(n["rect"], r) for r in radios)]
    lost = {}
    seen |= {f["id"] for f, _ in steps}  # also what came into sight only in the second round
    for _, nodes in steps:
        for n in nodes:
            if n["role"] not in OPERABLE or n["off"] or n["id"] in seen or n["id"] in rows or n["role"] in arrows:
                continue
            if n["role"] == "tab" and any(holds(b, n["rect"]) for b in bars):
                continue  # the arrow keys change it
            if n["role"] == "radio" and any(holds(g, n["rect"]) for g in groups):
                continue  # as with tabs
            if n["role"] == "button" and n["name"] in ("Remove", "Entfernen"):
                continue  # of a chip: Delete, when that has the focus
            if n["role"] == "button" and "event" in arrows and re.match(r"\w+day \d", n["name"]):
                continue  # the arrows go from day to day
            if n["role"] == "button" and n["name"] == "Show password":
                continue  # left out on purpose: Tab goes from one password to the next field
            lost[(n["role"], n["name"], n["id"])] = 1
    by_role = {}
    for role, name, _ in lost:
        by_role.setdefault(role, []).append(name)
    for role, names in by_role.items():
        if "emoji" in arrows and role == "button":
            names = [n for n in names if n == "Skin tone"]
            if not names:
                continue
        some = ", ".join(f"“{n}”" if n else "one without a name" for n in names[:4]) + (f" and {len(names) - 4} more" if len(names) > 4 else "")
        bad.append(f"not with Tab: {role} {some}")
    if not round_ and most > 20 and len(order) >= most:
        bad.append(f"more than {most} stops")
    return len(order), list(dict.fromkeys(bad))


def walk_all():
    views = [v for v in VIEWS if not ONLY or any(o.lower() in v[0].lower() for o in ONLY)]
    with ThreadPoolExecutor(3) as pool:
        found = list(pool.map(walk, views))
    rows = ["| View | Stops | What is missing |", "|---|---|---|"]
    rows += [f"| {name} | {n} | {'; '.join(bad).replace('|', '/') or 'nothing'} |" for name, n, bad in found]
    table = "\n".join(rows)
    print(table)
    missing = sum(bool(bad) for _, _, bad in found)
    if ONLY or not os.path.exists(DOC):
        return missing
    with open(DOC, encoding="utf-8") as f:
        text = f.read()
    text = re.sub(r"(<!-- walk -->\n).*?(\n<!-- end -->)", lambda m: m.group(1) + table + m.group(2), text, flags=re.S)
    with open(DOC, "w", encoding="utf-8") as f:
        f.write(text)
    return missing


def main():
    missing = walk_all()
    sys.exit(f"{missing} views have something missing" if missing else 0)


main()
