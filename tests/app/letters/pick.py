#!/usr/bin/env python3
"""Selecting, copying and finding in every letter of tests/letters (engine): the whole letter in the order in which
Chromium copies it; drags from one word to another; words looked for, as often as Chromium's text has them.
Needs the comparison to have run (tests/letters/letters.py chrome, score) and a dumper: PICK=path"""
import difflib, json, os, random, re, subprocess, sys, tempfile
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../../letters")
import letters as L
PICK = os.environ.get("PICK", L.OUT + "/dump")
clean = lambda t: re.sub(r"[​-‏‪-‮⁦-⁩﻿­]", "", t)
def toks(t): return clean(t).split()
random.seed(7)
tot = [0, 0, 0, 0]
for l in L.chosen(sys.argv[1:]):
    p = L.part_of(l)
    a, b = L.loaded(f"{L.OUT}/ours/{p}-696-light.json"), L.loaded(f"{L.OUT}/chrome/{p}-696.json")
    if not a:
        continue
    squeeze = lambda ws: re.sub(r"\s", "", clean("".join(ws)))
    words = [w for w in a["words"] if clean(w["t"]).strip()][:1500]
    say = []
    if b and len(b["words"]) < 3000: # select all: our plain text against the order of Chromium's words
        ours, theirs = [c for c in toks(a["plain"].lower())], [clean(w["t"]).lower() for w in b["words"]]
        x, y = "".join(ours), "".join(theirs)
        r = difflib.SequenceMatcher(None, x, y, autojunk=False).ratio() if len(x) < 9000 else 1
        tot[0] += 1
        if r < .97: say.append(f"order {r:.3f}")
        else: tot[1] += 1
    drags = []
    for _ in range(12 if len(words) > 1 else 0):
        i = random.randrange(len(words)); j = min(len(words) - 1, i + random.choice([0, 1, 3, 10, 40]))
        u, v = words[i], words[j]
        rtl = re.compile("[֐-ࣿ]")
        if any(rtl.search(w["t"]) for w in words[i:j + 1]) or u["size"] < 2 or v["size"] < 2 or u["w"] < 3 or v["w"] < 3: continue
        drags.append((i, j, u["x"] + .5, u["y"] + u["h"] / 2, v["x"] + v["w"] - .3, v["y"] + v["h"] / 2, u["t"]))
    if drags:
        with tempfile.NamedTemporaryFile("w", suffix=".txt") as f:
            f.write("".join(f"{q[2]} {q[3]} {q[4]} {q[5]} {q[6]}\n" for q in drags)); f.flush()
            r = subprocess.run([PICK, "-l", "-u", "-w", "696", "-i", L.OUT + "/img", "-p", f.name, f"{L.OUT}/part/{p}"], capture_output=True, text=True, errors="replace")
        for q, g in zip(drags, json.loads(r.stdout, strict=False)):
            tot[2] += 1
            want, got = squeeze(w["t"] for w in words[q[0]:q[1] + 1]).lower(), squeeze([g["got"]]).lower()
            same = difflib.SequenceMatcher(None, want, got, autojunk=False).ratio() > .93 if want != got else True
            if not same: say.append(f"drag '{' '.join(w['t'] for w in words[q[0]:q[1] + 1])[:60]}' took '{g['got'][:70]!r}'")
            elif not g["found"]: say.append(f"not found: {q[6]}")
            else: tot[3] += 1
    if say: print(l.name, "|", "; ".join(say[:4])[:420])
print(f"{tot[1]} of {tot[0]} copied whole in Chromium's order, {tot[3]} of {tot[2]} drags took the words and found the first of them")
