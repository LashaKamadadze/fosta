"""Pictures of named states (states/*.txt), compared with the accepted ones (golden/): used by gate.py.
The clock on the wall stands at Wednesday 14 October 2026, 10:24 in Tbilisi (clock.c), the fonts are those
of tools.nix, the letters those of --demo. By itself: tests/gate/run.sh golden:NAME, golden-all:NAME."""
import glob, html, os, re, shutil, time

SIZE = (1280, 800)
FAR, MANY = 10, 24  # a pixel differs when a channel is further off than FAR; the picture, when MANY pixels (at scale 1) do
TRIES = 3  # a caret blinks, a machine under load draws the last frame of a movement late


def states(folder):
    # Besides docs/headless.md: "@tall" makes room for things far down, "@back" gives the window its size again
    out = {}
    for f in sorted(glob.glob(f"{folder}/*.txt")):
        s = open(f).read()
        size = re.search(r"^# size (\d+) (\d+)", s, re.M)
        args = re.search(r"^# args (.*)", s, re.M)
        lang = re.search(r"^# lang (\S+)", s, re.M)  # of the system: ka_GE for Georgian, en_US for the clock with AM and PM
        out[os.path.basename(f)[:-4]] = (tuple(map(int, size.groups())) if size else SIZE, args[1].split() if args else ["--demo"], s, {"LANG": lang[1] + ".UTF-8"} if lang else {})
    return out


def distance(a, b):
    """How many pixels differ (as at scale 1), and where"""
    import numpy as np
    d = np.abs(a.astype("int16") - b.astype("int16")).max(axis=2) > FAR
    return d


def compare(gate, program, looks, only=None):
    import numpy as np
    from PIL import Image
    clock = gate.clock()
    if not clock:
        return gate.row("golden", "clock", gate.BAD, 0, "clock.c does not build", f"{gate.LOG}/clock.log")
    new, old, sheets = f"{gate.G}/golden-new", f"{gate.HERE}/golden", f"{gate.G}/sheets"
    os.makedirs(new, exist_ok=True)
    os.makedirs(sheets, exist_ok=True)
    differ = []

    def one(name, look):
        (w, h), args, script, more = all_[name]
        theme, scale = look
        full = f"{name}-{theme}-{scale}"
        log = f"{gate.LOG}/golden/{full}.log"
        shot, at = f"{new}/{full}.png", f"{gate.LOG}/golden/{full}.txt"
        os.makedirs(os.path.dirname(at), exist_ok=True)
        want = np.asarray(Image.open(f"{old}/{full}.webp").convert("RGB")) if os.path.exists(f"{old}/{full}.webp") else None
        t0 = time.time()
        for i in range(TRIES):
            # A longer rest at the second try, in case something was still moving; by whole beats of the caret (edit.c), which is lit or dark as at the first
            body = re.sub(r"^@tall$", f"size {w} 2600 {scale}", re.sub(r"^@back$", f"size {w} {h} {scale}", script, flags=re.M), flags=re.M)
            open(at, "w").write(f"wait {500 + 1060 * i}\n{body}\nwait {350 + 1060 * i}\nshot {shot}\nquit\n")
            code, _ = gate.run([program, *args, "--headless", at, "--size", f"{w}x{h}", "--scale", str(scale), "--theme", theme], log, 120,
                               env={"LD_PRELOAD": clock, "GATE_NOW": "1791959040"} | more)
            if code:
                continue
            is_ = np.asarray(Image.open(shot).convert("RGB"))
            if want is None or want.shape == is_.shape and distance(want, is_).sum() <= MANY * scale * scale:
                break
        s = time.time() - t0
        if code:
            differ.append((full, "does not get there"))
            return gate.row("golden", full, gate.BAD, s, "the script stops: " + gate.reason(log), log)
        for f in glob.glob(f"{sheets}/{full}.*"):
            os.remove(f)
        if want is None:
            return gate.row("golden", full, gate.BAD, s, "new, nobody has accepted it: tests/gate/accept.sh", shot)
        if want.shape != is_.shape:
            why = f"its size is {is_.shape[1]}x{is_.shape[0]}, was {want.shape[1]}x{want.shape[0]}"
        else:
            d = distance(want, is_)
            n = int(d.sum())
            if n <= MANY * scale * scale:
                os.remove(shot)
                return gate.row("golden", full, gate.OK, s)
            ys, xs = np.where(d)
            box = [int(v) for v in (xs.min(), ys.min(), xs.max() + 1, ys.max() + 1)]
            why = f"{n} pixels ({100 * n / d.size:.2f} %) differ, in {box[0] // scale},{box[1] // scale} to {box[2] // scale},{box[3] // scale}"
            grey = (is_.mean(axis=2, keepdims=True) * .35 + (150 if theme == "light" else 10)).clip(0, 255).repeat(3, axis=2).astype("uint8")
            grey[d] = (255, 0, 90)
            Image.fromarray(grey).save(f"{sheets}/{full}.diff.png")
        shutil.copy(shot, f"{sheets}/{full}.new.png")
        Image.fromarray(want).save(f"{sheets}/{full}.old.png")
        differ.append((full, why))
        gate.row("golden", full, gate.BAD, s, why, f"{sheets}/{full}.diff.png")

    all_ = states(f"{gate.T}/tests/gate/states")
    names = [n for n in all_ if not only or n in only]
    gate.pool([(one, n, look) for n in names for look in looks])
    if not only:  # what no state makes any more
        for f in glob.glob(f"{old}/*.webp"):
            if re.sub(r"-(dark|light)-\d\.webp$", "", os.path.basename(f)) not in all_:
                gate.row("golden", os.path.basename(f), gate.BAD, 0, "an accepted picture without a state: delete it", f)
    sheet(sheets, sorted(differ))


def sheet(sheets, differ):
    """old, new, difference, one under another"""
    out = ["<!doctype html><meta charset=utf-8><title>Pictures that differ</title><style>",
           "body{font:15px/1.5 Inter,system-ui,sans-serif;margin:24px;background:#1b1c1f;color:#e8e8ea}h2{font-size:17px;margin:32px 0 4px}p{margin:0 0 8px;color:#a5a7ad}",
           "div{display:grid;grid-template-columns:repeat(3,1fr);gap:12px}img{width:100%;border-radius:6px;display:block}figcaption{color:#a5a7ad}figure{margin:0}</style>",
           f"<h1>{len(differ)} pictures differ</h1><p>Made {time.strftime('%d %B %H:%M')}. If it is meant: tests/gate/accept.sh NAME ... \"why\". Click a picture to see it whole.</p>"]
    for full, why in differ:
        out.append(f"<h2>{full}</h2><p>{html.escape(why)}</p><div>")
        for part, said in (("old", "accepted"), ("new", "now"), ("diff", "difference")):
            if os.path.exists(f"{sheets}/{full}.{part}.png"):
                out.append(f"<figure><a href={full}.{part}.png><img loading=lazy src={full}.{part}.png></a><figcaption>{said}</figcaption></figure>")
        out.append("</div>")
    open(f"{sheets}/index.html", "w").write("\n".join(out))
