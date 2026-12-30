"""Scores what the engine made of a letter against Chromium, and puts the pictures side by side."""
import difflib, json
import numpy as np
from PIL import Image, ImageDraw, ImageFont

FONT = None


def font(n):
    global FONT
    if FONT is None:
        import os
        FONT = os.popen("fc-match -f '%{file}' Inter").read()
    return ImageFont.truetype(FONT, n)


def rgb(c): return tuple(int(c[i:i + 2], 16) for i in (2, 4, 6))
def far(a, b): return max(abs(int(x) - int(y)) for x, y in zip(a, b))


def ground(px, w, pad=0):
    """The commonest colour under a word."""
    x0, y0 = max(0, int(w["x"]) + pad), max(0, int(w["y"]) + pad)
    a = px[y0:y0 + max(2, int(w["h"])), x0:x0 + max(2, int(w["w"]))]
    if not a.size:
        return None
    v = a.reshape(-1, 3).astype(np.int64)
    keys = v[:, 0] << 16 | v[:, 1] << 8 | v[:, 2]
    k, n = np.unique(keys, return_counts=True)
    m = int(k[n.argmax()])
    return (m >> 16, m >> 8 & 255, m & 255)


def whole(words):
    """Pieces that touch are one word, wherever the element ends (addresses become links here, not there)."""
    out = []
    for w in words:
        p = out[-1] if out else None
        if p and abs(p["y"] - w["y"]) < 3 and abs(p["x"] + p["w"] - w["x"]) < 1.2 and len(p["t"]) < 200 and not (ord(w["t"][0]) >= 0x2E80 or ord(p["t"][-1]) >= 0x2E80 or 0x590 <= ord(w["t"][0]) < 0x700 or 0x590 <= ord(p["t"][-1]) < 0x700):
            p.update(t=p["t"] + w["t"], w=w["x"] + w["w"] - p["x"])
        else:
            out.append(dict(w))
    return out


def compare(ours, theirs, our_png, their_png, pad=16):
    a, b = whole(ours["words"][:3000]), whole(theirs["words"][:3000])
    sm = difflib.SequenceMatcher(None, [w["t"] for w in a], [w["t"] for w in b], autojunk=False)
    pairs = [(a[i + k], b[j + k]) for i, j, n in sm.get_matching_blocks() for k in range(n)]
    pa = np.asarray(Image.open(our_png).convert("RGB")) if pairs else None
    pb = np.asarray(Image.open(their_png).convert("RGB")) if pairs else None
    off, bad = 0, {"place": [], "size": [], "ink": [], "ground": [], "missing": [], "extra": []}
    n = max(len(pairs), 1)
    drift = []
    for i, (x, y) in enumerate(pairs):
        dx, dy = x["x"] - y["x"], (x["y"] + x["h"] / 2) - (y["y"] + y["h"] / 2)
        base = sorted(drift[-7:])[len(drift[-7:]) // 2] if drift else 0
        if abs(dx) > 4 + y["w"] * 0.02 or abs(dy - base) > 3:
            bad["place"].append((y["t"], round(dx), round(dy - base), round(y["x"]), round(y["y"])))
        drift.append(dy)
        if abs(x["size"] - y["size"]) > 0.6:
            bad["size"].append((y["t"], x["size"], y["size"]))
        if far(rgb(x["c"]), rgb(y["c"])) > 12:
            bad["ink"].append((y["t"], x["c"], y["c"]))
        if i < 500:
            ga = ground(pa, {**x, "x": x["x"] + pad, "y": x["y"] + pad})
            gb = ground(pb, y)
            if ga and gb and far(ga, gb) > 24:
                bad["ground"].append((y["t"], "%02x%02x%02x" % ga, "%02x%02x%02x" % gb))
    for tag, i0, i1, j0, j1 in sm.get_opcodes():
        if tag != "equal":
            bad["extra"] += [w["t"] for w in a[i0:i1]]
            bad["missing"] += [w["t"] for w in b[j0:j1]]
    bad["extra"] = [t for t in bad["extra"] if t not in "✓●"]
    ia, ib = {i["n"]: i for i in ours["images"]}, {i["n"]: i for i in theirs["images"]}
    bad["pictures"] = [(ib[k]["src"][-40:], [ib[k][q] for q in "xywh"], [ia[k][q] for q in "xywh"] if k in ia else None) for k in ib
                       if ib[k]["there"] and (k not in ia or any(abs(ia[k][q] - ib[k][q]) > 3 for q in "xwh"))]
    ba, bb = {i["id"]: i for i in ours["boxes"]}, {i["id"]: i for i in theirs["boxes"]}
    # bare tables count too: they carry the layout. What is as tall as the page may differ by its end
    bad["boxes"] = [(k, [bb[k][q] for q in "xywh"], [ba[k][q] for q in "xywh"] if k in ba else None) for k in bb
                    if bb[k]["w"] > 2 and bb[k]["h"] > 2 and (k not in ba or abs(ba[k]["x"] - bb[k]["x"]) > 4 or abs(ba[k]["w"] - bb[k]["w"]) > 4 or abs(ba[k]["h"] - bb[k]["h"]) > 4 + bb[k]["h"] * 0.03)]
    there = max(1, sum(i["there"] for i in ib.values()))
    parts = {
        "words": 2 * len(pairs) / max(1, len(a) + len(b)) if a or b else 1,
        "place": 1 - len(bad["place"]) / n, "size": 1 - len(bad["size"]) / n, "ink": 1 - len(bad["ink"]) / n, "ground": 1 - len(bad["ground"]) / min(n, 500),
        "pictures": 1 - len(bad["pictures"]) / there, "boxes": 1 - len(bad["boxes"]) / max(1, len(bb))}
    # where the content ends: margins under the last line are nobody's business
    ends = [max([1] + [w["y"] + w["h"] for w in q["words"]] + [i["y"] + i["h"] for i in q["images"] if i["there"]]) for q in (ours, theirs)]
    if len(theirs["words"]) >= 3000:
        ends = [max(1, max(p[k]["y"] + p[k]["h"] for p in pairs)) if pairs else 1 for k in (0, 1)]
    h = abs(ends[0] - ends[1]) / max(ends[1], 60)
    score = 100 * (.28 * parts["words"] + .27 * parts["place"] + .08 * parts["size"] + .1 * parts["ink"] + .09 * parts["ground"] + .08 * parts["pictures"] + .1 * parts["boxes"]) - min(10, h * 40)
    return {"score": round(max(0, score), 1), "parts": {k: round(v, 3) for k, v in parts.items()}, "h": [round(e) for e in ends], "w": [ours["w"], theirs["w"]], "bad": {k: v[:25] for k, v in bad.items() if v}}


def sheet(out, title, columns, most=2400, scale=1.0):
    """columns: [(label, png)]"""
    ims = []
    for label, f in columns:
        im = Image.open(f).convert("RGB")
        im = im.crop((0, 0, im.width, min(im.height, most)))
        if scale != 1:
            im = im.resize((max(1, round(im.width * scale)), max(1, round(im.height * scale))), Image.LANCZOS)
        ims.append((label, im))
    w, h = sum(i.width for _, i in ims) + 12 * (len(ims) + 1), max(i.height for _, i in ims) + 56
    s = Image.new("RGB", (w, h), "#7a8290")
    d, x = ImageDraw.Draw(s), 12
    d.text((12, 6), title, font=font(15), fill="#fff")
    for label, im in ims:
        d.text((x, 28), label, font=font(12), fill="#fff")
        s.paste(im, (x, 48))
        x += im.width + 12
    s.save(out)
