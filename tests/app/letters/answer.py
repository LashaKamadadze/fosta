#!/usr/bin/env python3
"""Forwards and answers every letter of tests/letters in the demo, and reads what goes out: are the words,
pictures, colours and sizes of the quoted letter still there?
  PROGRAM=path JOBS=4 answer.py [name...]     first: tests/letters/letters.py make; needs its python (Pillow, websocket)
Writes build/letters/sent/NAME-{f,r}.eml and pictures of the composer."""
import concurrent.futures as cf, difflib, email, email.policy, os, re, subprocess, sys, tempfile
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE + "/../../letters")
import letters as L
PROGRAM, SENT = os.environ["PROGRAM"], L.OUT + "/sent"
os.makedirs(SENT, exist_ok=True)

def send(l, how):
    out = f"{SENT}/{l.name}-{how}"
    for e in (".eml", ".png"):
        if os.path.exists(out + e):
            os.unlink(out + e)
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(d + "/c/fosta"); os.makedirs(d + "/run", mode=0o700)
        open(d + "/c/fosta/settings", "w").write("undo_send = 1\n")
        first = "key f\nwait 500\ntype zoe@example.org,\nwait 100\n" if how == "f" else "key r\nwait 500\ntype Seen, thank you.\nwait 100\n"
        open(d + "/s", "w").write(f"wait 500\n{first}shot {out}.png\nkey ctrl+enter\ncheck writing 0\nwait 2200\nsource {out}.eml\nquit\n")
        env = {k: v for k, v in os.environ.items() if k not in ("WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS")}
        env.update(HOME=d, TMPDIR=d, XDG_RUNTIME_DIR=d + "/run", XDG_CONFIG_HOME=d + "/c", XDG_DATA_HOME=d + "/d", XDG_CACHE_HOME=d + "/k", FOSTA_HOME_OK="1", FOSTA_PATIENCE="4")
        try:
            r = subprocess.run([PROGRAM, "--demo", "--headless", d + "/s", "--size", "1440x1300", f"{L.OUT}/eml/{l.name}.eml"], env=env, cwd=d, capture_output=True, text=True, errors="replace", timeout=150)
        except subprocess.TimeoutExpired:
            return "timeout"
        return "" if not r.returncode else (r.stdout + r.stderr)[-200:].replace("\n", " ")

def html_of(path):
    m = email.message_from_bytes(open(path, "rb").read(), policy=email.policy.default)
    h = m.get_body(("html",))
    t = m.get_body(("plain",))
    return (h.get_content() if h else None), (t.get_content() if t else None), m

def words(html, name, d):
    p = f"{d}/{name}.html"
    open(p, "w").write(html)
    subprocess.run([L.OUT + "/dump", "-l", "-u", "-w", "696", "-i", L.OUT + "/img", "-o", d, p], check=True, capture_output=True)
    return L.loaded(f"{p}-696-light.json")

def judge(l, how):
    f = f"{SENT}/{l.name}-{how}.eml"
    if not os.path.exists(f):
        return "nothing was sent"
    html, text, m = html_of(f)
    a = L.loaded(f"{L.OUT}/ours/{L.part_of(l)}-696-light.json") if l.raw is None else None
    if l.html is None or not html: # a letter without markup is answered without: every word of it, quoted
        if l.text is None or not text:
            return "nothing to compare" if l.raw is None else ""
        squeeze = lambda t: re.sub(r"[\s>\ufeff]+", "", t)
        body = l.text if isinstance(l.text, str) else l.text.decode(l.charset, "replace")
        sent = squeeze(text)
        if squeeze(body) in sent:
            return ""
        gone = [w for w in body.split() if squeeze(w) not in sent]
        return f"{len(gone)} words gone: {' '.join(gone)[:120]}" if gone else "the words stand in another order"
    os.makedirs(SENT + "/dump", exist_ok=True)
    b = words(html, f"{l.name}-{how}", SENT + "/dump")
    x, y = [w["t"] for w in a["words"]][:3000], [w["t"] for w in b["words"]][:3300] # our own words stand before it
    sm = difflib.SequenceMatcher(None, x, y, autojunk=False)
    pairs = [(a["words"][i + k], b["words"][j + k]) for i, j, n in sm.get_matching_blocks() for k in range(n)]
    lost = [x[i] for t, i0, i1, _, _ in sm.get_opcodes() if t in ("delete", "replace") for i in range(i0, i1)]
    ink = sum(p["c"] != q["c"] for p, q in pairs)
    size = sum(abs(p["size"] - q["size"]) > .6 for p, q in pairs)
    pics = (len(a["images"]), len(b["images"]))
    boxes = (sum(1 for q in a["boxes"] if q["bg"][:2] != "00"), sum(1 for q in b["boxes"] if q["bg"][:2] != "00"))
    say = []
    if lost: say.append(f"{len(lost)} of {len(x)} words gone: {' '.join(lost)[:110]}")
    if ink > len(pairs) * .05: say.append(f"ink {ink}/{len(pairs)}")
    if size > len(pairs) * .05: say.append(f"size {size}/{len(pairs)}")
    if pics[1] < pics[0]: say.append(f"pictures {pics[0]} -> {pics[1]}")
    if boxes[1] < boxes[0]: say.append(f"grounds {boxes[0]} -> {boxes[1]}")
    return "; ".join(say)

if __name__ == "__main__":
    ls = [l for l in L.base.LETTERS if not sys.argv[1:] or l.name in sys.argv[1:] or l.family in sys.argv[1:]]
    work = [(l, h) for l in ls for h in "fr"]
    good = 0
    with cf.ThreadPoolExecutor(int(os.environ.get("JOBS", "4"))) as ex:
        for (l, h), err in zip(work, ex.map(lambda w: "" if "JUDGE" in os.environ else send(*w), work)):
            try:
                say = "; ".join(filter(None, [err, judge(l, h)]))
            except Exception as e:
                say = f"{type(e).__name__} {e}"
            good += not say
            if say:
                print(f"{'forward' if h == 'f' else 'reply  '} {l.name:30} {say}", flush=True)
    print(good, "of", len(work), "whole")
