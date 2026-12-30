#!/usr/bin/env python3
"""The collection of letters and its comparison with Chromium.

  letters.py make                     writes build/letters/{img,eml,part}
  letters.py list
  letters.py chrome [name…]           Chromium's side, at each width (build/letters/chrome); once is enough
  letters.py score [name…]            the engine's side (build/letters/ours), scores.json and sheets
  letters.py contact MODE WIDTH FILE [name…]   many letters on one picture: MODE light, dark, keep or chrome
LETTERS_OUT and WIDTHS may be set; SCALE, TALL and COLS shape the contact sheet."""
import json, os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
ROOT = os.path.normpath(HERE + "/../..")
OUT = os.environ.get("LETTERS_OUT", ROOT + "/build/letters")
import base
import c1_makers, c2_people, c3_world, c4_rest  # noqa: F401  they fill base.LETTERS


def make():
    base.pictures(OUT + "/img")
    for d in ("eml", "part"):
        os.makedirs(f"{OUT}/{d}", exist_ok=True)
    for l in base.LETTERS:
        with open(f"{OUT}/eml/{l.name}.eml", "wb") as f:
            f.write(base.eml(l, OUT + "/img"))
        if l.raw is not None:
            continue
        # The part a reader shows, for the engine alone
        kind = ".html" if l.html is not None and l.name not in ("broken-empty-html", "broken-hidden-words") else ".flowed.txt" if l.flowed else ".txt"
        body = l.html if kind == ".html" else l.text
        with open(f"{OUT}/part/{l.name}{kind}", "wb") as f:
            f.write(body if isinstance(body, bytes) else body.encode())


WIDTHS = [int(w) for w in os.environ.get("WIDTHS", "340,696,960").split(",")]  # the sheet of a telephone, of a letter, the widest


def chosen(names):
    return [l for l in base.LETTERS if l.raw is None and (not names or any(l.name == n or l.family == n for n in names))]


def part_of(l):
    for k in (".html", ".flowed.txt", ".txt"):
        if os.path.exists(f"{OUT}/part/{l.name}{k}"):
            return l.name + k


def dump(names, mode, width, more=(), out="ours"):
    os.makedirs(f"{OUT}/{out}", exist_ok=True)
    cmd = [OUT + "/dump", *{"light": ["-l"], "dark": [], "keep": ["-k"]}[mode], *more, "-w", str(width), "-i", OUT + "/img", "-o", f"{OUT}/{out}"]
    r = subprocess.run(cmd + [f"{OUT}/part/{n}" for n in names], capture_output=True, text=True)
    if r.returncode:
        for n in names:  # one of them brings it down: find it
            r = subprocess.run(cmd + [f"{OUT}/part/{n}"], capture_output=True, text=True)
            if r.returncode:
                print(f"CRASH {n} {mode} {width}: {r.returncode} {r.stderr[-300:]}")
    return r.stderr


def loaded(path):
    try:
        return json.load(open(path, encoding="utf-8", errors="replace"))
    except FileNotFoundError:
        return None


def chrome(names):
    from chrome import Chrome
    os.makedirs(OUT + "/chrome", exist_ok=True)
    fonts = ["Inter", "JetBrainsMono Nerd Font", "Noto Serif"]
    designed, plain = Chrome(OUT + "/img", fonts), Chrome(OUT + "/img", fonts, 15)  # font sizes by keyword go with the reader's own size in a letter nobody designed
    for l in chosen(names):
        p = part_of(l)
        for w in WIDTHS:
            f = f"{OUT}/chrome/{p}-{w}"
            if p.endswith(".txt"):
                continue
            ours = loaded(f"{OUT}/ours/{p}-{w}-light.json")
            c = designed if not ours or ours["designed"] else plain
            r = c.show(open(f"{OUT}/part/{p}").read(), w, f + ".png", designed=not ours or ours["designed"])
            json.dump(r, open(f + ".json", "w"))
    designed.close()
    plain.close()


def score(names):
    from compare import compare, sheet
    os.makedirs(OUT + "/sheets", exist_ok=True)
    ls = chosen(names)
    parts = [part_of(l) for l in ls]
    all_ = loaded(OUT + "/scores.json") or {}
    for w in WIDTHS:
        dump(parts, "light", w, ["-u"])
        dump(parts, "dark", w, ["-u"])
        for l, p in zip(ls, parts):
            ours, theirs = loaded(f"{OUT}/ours/{p}-{w}-light.json"), loaded(f"{OUT}/chrome/{p}-{w}.json")
            if not ours or not theirs:
                continue
            a, b = f"{OUT}/ours/{p}-{w}-light.png", f"{OUT}/chrome/{p}-{w}.png"
            r = compare(ours, theirs, a, b)
            all_[f"{l.name}@{w}"] = r
            sheet(f"{OUT}/sheets/{l.name}-{w}.png", f"{l.name}  {w} px  score {r['score']}", [("Chromium", b), ("Fosta light", a), ("Fosta dark", f"{OUT}/ours/{p}-{w}-dark.png")])
    json.dump(all_, open(OUT + "/scores.json", "w"), indent=0)
    rows = sorted((v["score"], k) for k, v in all_.items() if not names or k.split("@")[0] in {l.name for l in ls})
    for s, k in rows:
        if s < 97 or names:
            r = all_[k]
            print(f"{s:5} {k:42} " + " ".join(f"{q} {v}" for q, v in r["parts"].items() if v < .995) + f"  h {r['h'][0]:.0f}/{r['h'][1]:.0f} w {r['w'][0]:.0f}/{r['w'][1]:.0f}")
    print(len(rows), "compared,", sum(s >= 97 for s, _ in rows), "at 97 or better, mean", round(sum(s for s, _ in rows) / max(1, len(rows)), 1))


def contact(mode, width, out, names):
    from PIL import Image
    from compare import font
    from PIL import ImageDraw
    ims = []
    for l in chosen(names):
        p = part_of(l)
        f = f"{OUT}/chrome/{p}-{width}.png" if mode == "chrome" else f"{OUT}/ours/{p}-{width}-{mode}.png"
        if os.path.exists(f):
            im = Image.open(f).convert("RGB")
            k = float(os.environ.get("SCALE", ".5"))
            im = im.crop((0, 0, im.width, min(im.height, int(os.environ.get("TALL", "1100")))))
            ims.append((l.name, im.resize((max(1, int(im.width * k)), max(1, int(im.height * k))), Image.LANCZOS)))
    cols = int(os.environ.get("COLS", "4"))
    heights = [0] * cols
    place = []
    cw = max(i.width for _, i in ims) + 10
    for n, im in ims:
        c = heights.index(min(heights))
        place.append((n, im, c * cw + 5, heights[c]))
        heights[c] += im.height + 24
    s = Image.new("RGB", (cols * cw, max(heights)), "#7a8290")
    d = ImageDraw.Draw(s)
    for n, im, x, y in place:
        d.text((x, y + 4), n, font=font(12), fill="#fff")
        s.paste(im, (x, y + 21))
    s.save(out)
    print(out, s.size)


if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else "help"
    if what == "make":
        make()
        print(len(base.LETTERS), "letters in", OUT)
    elif what == "list":
        fam = {}
        for l in base.LETTERS:
            fam.setdefault(l.family, []).append(l.name)
        for k, v in fam.items():
            print(f"{k:16} {len(v):3}  {' '.join(v)}")
    elif what == "chrome":
        chrome(sys.argv[2:])
    elif what == "score":
        score(sys.argv[2:])
    elif what == "contact":
        contact(sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5:])
    else:
        print(__doc__)
