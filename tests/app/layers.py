"""Every gesture over everything that can lie over the letters: see layers.sh. A script for `--headless` is made for each case:
what is under the thing is noted (`keep`), the gesture comes, and the mail, the choice, the zoom and how far everything is
scrolled have to be the same (`check under same`)."""
import concurrent.futures, os, subprocess, sys, tempfile

PROGRAM, WORDS = sys.argv[1], sys.argv[2:]
NARROW, WIDE = (420, 800), (1400, 900)
LIST = []
LETTER = ["key /", "type svaneti-four-days", "key enter", "wait 500", "key down", "key enter", "wait 900"]
DAY = ["cmd calendar-beside", "wait 350"]

# Gestures at one place P. "still" ones leave the thing where it is, so that they come one after the other in one run
STILL = {
    "swipe left": ["swipe {p} 300 0"], "swipe right": ["swipe {p} -300 0"], "swipe up": ["swipe {p} 0 200"], "swipe down": ["swipe {p} 0 -200"],
    "finger left": ["finger {p} 300 0"], "finger right": ["finger {p} -300 0"], "finger up": ["finger {p} 0 200"], "finger down": ["finger {p} 0 -200"],
    "wheel": ["scroll {p} 0 160", "scroll {p} 0 -80"], "wheel sideways": ["scroll {p} 160 0"],
    "wheel with Shift": ["hold shift", "scroll {p} 0 160", "hold"], "wheel with Ctrl": ["hold ctrl", "scroll {p} 0 -80", "scroll {p} 0 -80", "hold"],
    "two fingers with Ctrl": ["hold ctrl", "swipe {p} 0 -60", "hold"], "pinch apart": ["pinch {p} 3"], "pinch together": ["pinch {p} -4"],
}
HANDS = {
    "long press": ["press {p}"], "right button": ["rclick {p}"], "middle button": ["mclick {p}"], "drag": ["drag {p} {q}"], "drag sideways": ["drag {p} {s}"],
}
KEYS = {f"key {k}": [f"key {k}"] for k in ("pagedown", "end", "j", "x", "s", "#")}  # one after the other; those below may close what has them
LAST = {"back button": ["back {p}"], **{f"key {k}": [f"key {k}"] for k in ("e", "delete", "space")}}

class Thing:
    def __init__(self, name, way, at, sizes=(NARROW, WIDE), under=("list", "letter"), keys=True, hands=True, still=True, without=()):
        self.__dict__.update(locals())

mid = lambda w, h: (w // 2, h // 2)
THINGS = [
    Thing("day over the letters", DAY, lambda w, h: (300, 500), sizes=(NARROW,)),
    Thing("day over the letters, its head", DAY, lambda w, h: (200, 80), sizes=(NARROW,)),
    Thing("day beside the letters", DAY, lambda w, h: (w - 100, 500), sizes=(WIDE,), keys=False),
    Thing("mailboxes over the letters", ["cmd sidebar", "wait 350"], lambda w, h: (150, 420), sizes=(NARROW,)),
    Thing("calendar", ["cmd go-calendar", "wait 400"], lambda w, h: (w - 150, 500)),
    Thing("calendar, month", ["cmd go-calendar", "wait 300", "key m", "wait 400"], lambda w, h: (w - 150, 500)),
    Thing("contacts", ["cmd go-contacts", "wait 400"], lambda w, h: (w - 150, 500)),
    Thing("settings", ["cmd settings", "wait 300"], mid),
    Thing("commands", ["cmd palette", "wait 300"], lambda w, h: (w // 2, 220)),
    Thing("shortcuts", ["cmd shortcuts", "wait 300"], mid),
    Thing("print", ["cmd print", "wait 600"], mid, under=("letter",)),
    Thing("form of an event", ["key ctrl+shift+e", "wait 500"], mid),
    Thing("event about a letter", ["cmd letter-event", "wait 500"], mid, under=("letter",)),
    Thing("question", ["cmd letter-event", "wait 400", "click \"Title\" text", "type x", "key esc", "expect \"Keep editing\"", "wait 200"], lambda w, h: (w // 2, int(h * .44)), under=("letter",)),
    Thing("form of a contact", ["cmd new-contact", "wait 500"], mid),
    Thing("quick entry", DAY + ["click {x} 640", "wait 400"], "\"What and when\" text"),
    Thing("card of an event", DAY + ["key t", "wait 200", "click \"Lyon: loom table walkthrough\" event", "wait 400"], "\"Edit\" button"),
    Thing("menu of a letter", ["rclick {row} 200", "wait 300"], lambda w, h: (215 if w < 640 else 455, 230), under=("list",), hands=False, without=("key space",)),
    Thing("letter being written", ["cmd compose", "wait 600"], "\"Subject\" text"),
    Thing("letter being written, its words", ["cmd compose", "wait 600"], lambda w, h: (w // 2 if w < 640 else w - 260, h - 200)),
    Thing("file of a letter", ["click \"svaneti-four-days.pdf\"", "wait 900"], mid, under=("letter",)),
    Thing("message at the foot", ["cmd refresh", "wait 100"], "\"Checking for mail\"", under=("list",), keys=False, hands=False),
    Thing("find in the letter", ["cmd find", "wait 300"], "\"Find in this conversation\" text", under=("letter",), keys=False),
]


def cases():
    for t in THINGS:
        for size in t.sizes:
            for under in t.under:
                w, h = size
                x = 300 if w < 640 else w - 150
                p = t.at if not callable(t.at) else t.at(w, h)
                place = p if isinstance(p, str) else f"{p[0]} {p[1]}"
                # A drag has to end somewhere, and a name has no neighbour
                q, s = (place, place) if isinstance(p, str) else (f"{p[0] + 40} {p[1] + 90}", f"{p[0] - 150} {p[1] + 5}")
                begin = [f"size {w} {h} 1", "wait 200"] + (LETTER if under == "letter" else LIST) + ["wait 300"]
                groups = ([list(STILL.items())] if t.still else []) + [[g] for g in (HANDS.items() if t.hands else [])] + ([list(KEYS.items())] + [[g] for g in LAST.items()] if t.keys else [])
                if os.environ.get("ALL"):
                    groups = [[g] for one in groups for g in one]
                for group in groups:
                    group = [g for g in group if g[0] not in t.without]
                    if not group:
                        continue
                    lines = begin + [l.replace("{x}", str(x)).replace("{row}", "200" if w < 640 else "440") for l in t.way] + ["keep"]
                    for name, does in group:
                        lines += [f"# {name}"] + [l.format(p=place, q=q, s=s) for l in does] + ["wait 60", "check under same"]
                    yield f"{t.name}, {w} px, over the {under}: {group[0][0] if len(group) == 1 else 'one hand after the other' if group[0][0] in STILL else 'keys'}", lines


def run(case):
    name, lines = case
    with tempfile.NamedTemporaryFile("w", suffix=".txt", prefix="fosta-layers-", delete=False) as f:
        f.write("\n".join(lines) + "\nquit\n")
    try:
        p = subprocess.run([PROGRAM, "--demo", "--headless", f.name], capture_output=True, text=True, timeout=60)
        said, code = (p.stdout + p.stderr).strip(), p.returncode
    except subprocess.TimeoutExpired:
        said, code = "it hangs", 1
    os.unlink(f.name)
    if code == 0:
        return name, ""
    try:
        at = int(said.splitlines()[-1].split(":")[1])
        does = next(l[2:] for l in reversed(lines[:at]) if l.startswith("# "))
    except (StopIteration, ValueError, IndexError):
        does = "on the way there"
    return name, f"{does}: {said.splitlines()[-1].split(': ', 1)[-1] if said else code}"


todo = [c for c in cases() if all(w in c[0] for w in WORDS)]
bad = 0
with concurrent.futures.ThreadPoolExecutor(int(os.environ.get("JOBS", 8))) as pool:
    for name, wrong in pool.map(run, todo):
        if wrong:
            bad += 1
            print(f"FAILED  {name}\n        {wrong}", flush=True)
print(f"{len(todo) - bad} of {len(todo)} held")
sys.exit(bad > 0 or not todo)
