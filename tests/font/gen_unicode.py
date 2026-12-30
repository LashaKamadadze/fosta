# Writes src/font/unidata.h from the Unicode Character Database:
#   nix build --out-link /tmp/ucd nixpkgs#unicode-character-database
#   python3 tests/font/gen_unicode.py /tmp/ucd/share/unicode > src/font/unidata.h
import sys, re, collections
D = sys.argv[1]
MAX = 0x110000

def rows(name):
    for line in open(f"{D}/{name}", encoding="utf-8"):
        line = line.split("#")[0].strip()
        if line:
            yield [x.strip() for x in line.split(";")]

def span(s):
    a, _, b = s.partition("..")
    return int(a, 16), int(b or a, 16)

def prop(name, default, col=1, only=None):
    v = [default] * MAX
    for r in rows(name):
        if only and not only(r): continue
        a, b = span(r[0])
        for c in range(a, b + 1): v[c] = r[col]
    return v

# Defaults for code points nobody has assigned
def missing(name, v, short):
    for line in open(f"{D}/{name}", encoding="utf-8"):
        m = re.match(r"# @missing: (\S+); (\S+)", line)
        if m:
            a, b = span(m[1])
            for c in range(a, b + 1): v[c] = short[m[2]]

BIDI = "L R AL EN ES ET AN CS NSM BN B S WS ON LRE LRO RLE RLO PDF LRI RLI FSI PDI".split()
LB = ("AL AI AK AP AS B2 BA BB BK CB CJ CL CM CP CR EB EM EX GL H2 H3 HH HL HY ID IN IS JL JT JV LF NL NS NU OP PO PR QU RI "
      "SA SG SP SY VF VI WJ XX ZW ZWJ").split()
GCB = "Other CR LF Control Extend ZWJ Regional_Indicator Prepend SpacingMark L V T LV LVT".split()
JOIN = "U R D L C T".split()
ISC = ["Other"] + sorted({r[1] for r in rows("IndicSyllabicCategory.txt")})
IPC = ["NA"] + sorted({r[1] for r in rows("IndicPositionalCategory.txt")})

bidi = ["L"] * MAX
missing("extracted/DerivedBidiClass.txt", bidi, {"Left_To_Right": "L", "Right_To_Left": "R", "Arabic_Letter": "AL", "European_Terminator": "ET"})
for r in rows("extracted/DerivedBidiClass.txt"):
    a, b = span(r[0])
    for c in range(a, b + 1): bidi[c] = r[1]
lb = ["XX"] * MAX
for r in rows("LineBreak.txt"):
    a, b = span(r[0])
    for c in range(a, b + 1): lb[c] = r[1]
gcb = prop("auxiliary/GraphemeBreakProperty.txt", "Other")
incb = prop("DerivedCoreProperties.txt", "None", 2, lambda r: r[1] == "InCB")
ignorable = prop("DerivedCoreProperties.txt", "", 1, lambda r: r[1] == "Default_Ignorable_Code_Point")
pict = prop("emoji/emoji-data.txt", "", 1, lambda r: r[1] == "Extended_Pictographic")
emoji = prop("emoji/emoji-data.txt", "", 1, lambda r: r[1] == "Emoji")
epres = prop("emoji/emoji-data.txt", "", 1, lambda r: r[1] == "Emoji_Presentation")
ea = prop("EastAsianWidth.txt", "N")
join = prop("extracted/DerivedJoiningType.txt", "U")
isc = prop("IndicSyllabicCategory.txt", "Other")
ipc = prop("IndicPositionalCategory.txt", "NA")
script = prop("Scripts.txt", "Unknown")
gc, ccc, decomp = ["Cn"] * MAX, [0] * MAX, {}
first = None
for r in rows("UnicodeData.txt"):
    c = int(r[0], 16)
    a = c
    if r[1].endswith("First>"): first = c; continue
    if r[1].endswith("Last>"): a = first
    for k in range(a, c + 1): gc[k] = r[2]; ccc[k] = int(r[3])
    if r[5] and r[5][0] != "<": decomp[c] = [int(x, 16) for x in r[5].split()]

iso = {r[2]: r[1] for r in rows("PropertyValueAliases.txt") if r[0] == "sc"}
SCRIPTS = ["Unknown", "Common", "Inherited", "Latin", "Greek", "Cyrillic", "Georgian", "Hebrew", "Arabic", "Devanagari", "Thai", "Han", "Hiragana",
           "Katakana", "Hangul"]
SCRIPTS += sorted(set(script) - set(SCRIPTS))

F = ["WIDE", "PICT", "EMOJI", "EPRES", "PI", "PF", "MARK", "CN", "IGNORE", "CONS", "LINK", "CEXT", "MN"]
def flags(c):
    return (ea[c] in "FWH" and ea[c] != "N") << 0 | bool(pict[c]) << 1 | bool(emoji[c]) << 2 | bool(epres[c]) << 3 | (gc[c] == "Pi") << 4 | \
        (gc[c] == "Pf") << 5 | (gc[c] in ("Mn", "Mc", "Me")) << 6 | (gc[c] == "Cn") << 7 | bool(ignorable[c]) << 8 | \
        (incb[c] == "Consonant") << 9 | (incb[c] == "Linker") << 10 | (incb[c] == "Extend") << 11 | (gc[c] == "Mn") << 12

recs, runs, last = {}, [], None
for c in range(MAX):
    r = (BIDI.index(bidi[c]), LB.index(lb[c]), GCB.index(gcb[c]), SCRIPTS.index(script[c]), JOIN.index(join[c]), ccc[c],
         ISC.index(isc[c]), IPC.index(ipc[c]), flags(c))
    if r != last:
        runs.append((c, recs.setdefault(r, len(recs))))
        last = r
assert len(recs) <= 2048, len(recs)

def table(decl, items, width=140):
    print(decl + " = {")
    line = "   "
    for x in items:
        if len(line) + len(x) + 2 > width: print(line); line = "   "
        line += " " + x + ","
    print(line)
    print("};")

def enum(prefix, names):
    print("enum { " + ", ".join(prefix + n.upper() for n in names) + " };")

ver = re.search(r"(\d+\.\d+\.\d+)", open(f"{D}/LineBreak.txt").readline())[1]
print(f"// Properties of characters, Unicode {ver}. Written by tests/font/gen_unicode.py from the Unicode Character Database.")
print("#pragma once")
print('#include "base/base.h"')
print("// clang-format off")
enum("BC_", BIDI)
enum("LB_", LB)
enum("GB_", ["other", "cr", "lf", "control", "extend", "zwj", "ri", "prepend", "spacing", "l", "v", "t", "lv", "lvt"])
enum("JT_", JOIN)
enum("IS_", ISC)
enum("IP_", IPC)
enum("SC_", SCRIPTS)
print("enum { " + ", ".join(f"UF_{n} = {1 << i}" for i, n in enumerate(F)) + " };")
print("typedef struct { u8 bidi, lb, gb, script, join, ccc, isc, ipc; u16 flags; } UniRec;")
print("#ifdef UNI_TABLES")
table("static const char uni_script_tag[][5]", [f'"{iso.get(s, "Zzzz")}"' for s in SCRIPTS])
table("static const UniRec uni_recs[]", ["{" + ",".join(map(str, r)) + "}" for r in recs])
print("// Each entry holds from its code point (upper 21 bits) to the next; the lower 11 bits are the record")
table("static const u32 uni_runs[]", [hex(c << 11 | r) for c, r in runs])
idx, k = [], 0
for page in range(0x200):
    while k + 1 < len(runs) and runs[k + 1][0] <= page << 8: k += 1
    idx.append(k)
table("static const u16 uni_page[]", map(str, idx))

mirror = [(int(a, 16), int(b, 16)) for a, b in rows("BidiMirroring.txt")]
table("static const u32 uni_mirror[][2]", [f"{{{a},{b}}}" for a, b in mirror])
brackets = [(int(a, 16), int(b, 16), t) for a, b, t in rows("BidiBrackets.txt")]
table("static const u16 uni_brackets[][2]", [f"{{{a},{b}}}" for a, b, t in brackets if t == "o"])

# Canonical pairs: composed, first, second. Excluded ones only take apart.
excl = {int(r[0], 16) for r in rows("CompositionExclusions.txt")}
pairs, single = [], []
for c, d in sorted(decomp.items()):
    if len(d) == 1: single.append((c, d[0]))
    else: pairs.append((c, d[0], d[1], c in excl or ccc[c] != 0 or ccc[d[0]] != 0))
print("// Canonical decompositions into two, in order; the top bit of the last marks those that are never put together again")
table("static const u32 uni_pairs[][3]", [f"{{{a},{b},{c | (x << 31)}}}" for a, b, c, x in pairs])
single = [(a, b) for a, b in single if not (0xF900 <= a <= 0xFAFF or a >= 0x2F800)]
table("static const u16 uni_single[][2]", [f"{{{a},{b}}}" for a, b in single])
print("#endif")
sys.stderr.write(f"{len(recs)} records, {len(runs)} runs, {len(pairs)} pairs, {len(single)} single, {len(mirror)} mirrored\n")
