# Holds our fonts against FreeType and HarfBuzz.
#   python3 compare.py probe outlines|shape [filter]
# needs freetype-py, uharfbuzz (nixpkgs python3Packages); build probe with
#   gcc -std=gnu23 -Isrc tests/font/probe.c src/font/*.c src/draw/image*.c src/draw/inflate.c src/base/base.c -lm -lpthread -o probe
import sys, subprocess, random, glob, os, unicodedata
import freetype as ft, uharfbuzz as hb

class Probe:
    def __init__(self, exe): self.p = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    def ask(self, s):
        self.p.stdin.write(s + "\n"); self.p.stdin.flush()
        return self.p.stdout.readline().rstrip("\n")

def fonts():
    out = subprocess.run(["fc-list", ":", "file", "index", "family"], capture_output=True, text=True).stdout
    seen = {}
    for l in out.splitlines():
        path = l.split(":")[0]
        seen.setdefault(os.path.basename(path), path)
    return seen
FONTS = fonts()
def font(name): return FONTS.get(name)

SETS = [("Inter.ttc", 0, 400), ("Inter.ttc", 10, 400), ("InterVariable.ttf", 0, 400), ("InterVariable.ttf", 0, 650), ("DejaVuSans.ttf", 0, 400), ("NotoSans.ttf", 0, 400),
        ("NotoSans.ttf", 0, 700), ("NotoSansGeorgian.ttf", 0, 400), ("NotoSansGeorgian.ttf", 0, 600), ("NotoSansCJK-VF.otf.ttc", 0, 400), ("NotoSansCJK-VF.otf.ttc", 2, 700),
        ("texgyreheros-regular.otf", 0, 400), ("texgyrepagella-regular.otf", 0, 400), ("JetBrainsMonoNerdFont-Regular.ttf", 0, 400), ("NotoSansArabic.ttf", 0, 500),
        ("NotoSansDevanagari.ttf", 0, 400), ("LiberationSans-Regular.ttf", 0, 400), ("FreeSans.otf", 0, 400), ("FreeSans.ttf", 0, 400), ("NotoSansThai.ttf", 0, 700)]

def outlines(probe, only):
    for name, index, weight in SETS:
        path = font(name)
        if not path or only not in name: 
            if only in name: print("missing", name)
            continue
        face = ft.Face(path, index)
        units, count = map(int, probe.ask(f"F {path} {index} {weight}").split())
        var = False
        try:
            info = face.get_variation_info()
            face.set_var_design_coords([weight if a.tag == "wght" else a.default for a in info.axes]); var = True
        except Exception: pass
        rnd = random.Random(1)
        ids = range(count) if count < 3000 else sorted(rnd.sample(range(count), 3000))
        bad = adv = 0
        worst = 0
        for g in ids:
            face.load_glyph(g, ft.FT_LOAD_NO_SCALE | ft.FT_LOAD_NO_BITMAP)
            o = face.glyph.outline
            a = float(probe.ask(f"A {g}"))
            if abs(a - face.glyph.linearHoriAdvance) > 1.01 and abs(a - face.glyph.metrics.horiAdvance) > 1.01:
                adv += 1
                if adv < 4: print("  advance", g, a, face.glyph.metrics.horiAdvance)
            ours = [t for t in probe.ask(f"O {g}").split()]
            pts = [(float(t.split(",")[0]), float(t.split(",")[1])) for t in ours]
            theirs = list(o.points)
            # Contours that end where they began: FreeType may keep the point
            if len(pts) != len(theirs):
                bx = lambda q: (min(x for x, _ in q), min(y for _, y in q), max(x for x, _ in q), max(y for _, y in q)) if q else (0, 0, 0, 0)
                d = max(abs(x - y) for x, y in zip(bx(pts), bx(theirs)))
                if d > 2 or not pts: bad += 1; print("  points", g, len(pts), len(theirs)) if bad < 6 else None
                continue
            d = max([max(abs(x - u), abs(y - v)) for (x, y), (u, v) in zip(pts, theirs)], default=0)
            worst = max(worst, d)
            if d > 1.6:
                bad += 1
                if bad < 6: print("  outline", g, face.get_glyph_name(g) if face.has_glyph_names else "", d)
        print(f"{name}#{index} {weight}{' var' if var else ''}: {len(list(ids))} glyphs, {bad} differ, {adv} advances differ, largest {worst:.2f}")

LATIN = """Sphinx of black quartz, judge my vow. AVATAR Tokyo WAVE Type "Yes," To. P. LT fi fl ffi office efficient 12:30 3x4 -> <- => != 1/2 (H) [x]
Größe façade naïve Čeština Łódź İstanbul Tiếng Việt é ạ̈ q̃ x̂́ © ™ € 10 % Æsop œuvre ĳ ǆ
AT&T www.example.com user@example.com +995 (32) 2 12-34-56""".split("\n")
TEXTS = {
 "Latn": LATIN, "Cyrl": ["Съешь же ещё этих мягких французских булок, да выпей чаю", "Ґанок Їжак ў ђ ќ й е́"], "Grek": ["Ξεσκεπάζω την ψυχοφθόρα βδελυγμία", "ἄνθρωπος ᾧ"],
 "Geor": ["გამარჯობა მსოფლიო, როგორ ხართ?", "ᲒᲐᲛᲐᲠᲯᲝᲑᲐ"],
 "Arab": ["السلام عليكم ورحمة الله وبركاته", "بِسْمِ ٱللَّهِ ٱلرَّحْمَٰنِ ٱلرَّحِيمِ", "مرحبا بالعالم ١٢٣٤ (نعم)", "لا إله إلا الله محمد", "می‌خواهم کتاب‌ها", "پاکستان ٹھیک ہے گیا", "ـهـ ه‍ ‍ه"],
 "Hebr": ["שלום עולם", "בְּרֵאשִׁית בָּרָא אֱלֹהִים אֵת הַשָּׁמַיִם", "(ירושלים) \"צה״ל\""],
 "Deva": ["नमस्ते दुनिया", "हिन्दी में लिखा हुआ", "क्षत्रिय ज्ञान श्री र्क र्कि क्रि", "विद्यार्थी राष्ट्र कृष्ण द्ध ट्ठ", "क्‍ष क्‌ष ड़ ढ़ फ़ि", "स्त्रीत्व अर्थशास्त्र र्‍य कर्त्ता", "।॥ १२३ ॐ हूँ रु रू"],
 "Beng": ["আমার সোনার বাংলা", "কর্তৃপক্ষ স্বাস্থ্য র্যা র‍্যা কো কৌ", "বিদ্যার্থী ত্রি ক্ষ্ম"],
 "Taml": ["தமிழ் மொழி", "கொ கோ கௌ ஸ்ரீ க்ஷ"], "Telu": ["తెలుగు భాష క్ష్మి", "స్త్రీ ప్రశ్న కర్మ"], "Gujr": ["ગુજરાતી ભાષા ક્ષ ર્ક ત્રિ"], "Guru": ["ਪੰਜਾਬੀ ਭਾਸ਼ਾ ਪ੍ਰ ਸ੍ਵੈ"],
 "Knda": ["ಕನ್ನಡ ಭಾಷೆ ಕ್ಷ ರ್ಕ ಸ್ತ್ರೀ ಕೊ ಕೋ"], "Mlym": ["മലയാളം ഭാഷ ക്ഷ ര്ക കൊ കൌ സ്ത്രീ പ്രധാന"], "Orya": ["ଓଡ଼ିଆ ଭାଷା କ୍ଷ ର୍କ କୋ"],
 "Thai": ["ภาษาไทยเป็นภาษาที่มีวรรณยุกต์", "น้ำ กำ ที่นี่ ปู่ ฐาน ญู", "เก็บค่าไฟฟ้า ๑๒๓"], "Laoo": ["ພາສາລາວ ນ້ຳ ຢູ່"],
 "Hani": ["日本語中文漢字，。「」"], "Hang": ["한국어 안녕하세요", "한글"], "Hira": ["ひらがな が が ぱ"],
 "Zyyy": ["👨‍👩‍👧‍👦🇬🇪🇫🇷👍🏽1️⃣#️⃣🏳️‍🌈👩🏿‍🚀❤️‍🔥😀🧑🏻‍🤝‍🧑🏿🏴󠁧󠁢󠁥󠁮󠁧󠁿"],
 "Khmr": ["ភាសាខ្មែរ"], "Mymr": ["မြန်မာဘာသာ"], "Tibt": ["བོད་སྐད་"], "Ethi": ["አማርኛ"], "Armn": ["Հայերեն լեզու և"], "Syrc": ["ܣܘܪܝܝܐ"], "Nkoo": ["ߒߞߏ"], "Sinh": ["සිංහල භාෂාව ක්‍ෂ ශ්‍රී"],
}
SHAPE = [("Inter.ttc", 0, 400, "Latn Cyrl Grek"), ("InterVariable.ttf", 0, 600, "Latn Cyrl Grek"), ("DejaVuSans.ttf", 0, 400, "Latn Cyrl Grek Geor Arab Hebr Armn Laoo"),
         ("NotoSans.ttf", 0, 400, "Latn Cyrl Grek Deva"), ("NotoSans.ttf", 0, 700, "Latn Cyrl Grek"), ("NotoSansGeorgian.ttf", 0, 600, "Geor"), ("JetBrainsMonoNerdFont-Regular.ttf", 0, 400, "Latn Cyrl"),
         ("LiberationSans-Regular.ttf", 0, 400, "Latn Cyrl Grek Hebr"), ("texgyreheros-regular.otf", 0, 400, "Latn"), ("texgyrepagella-regular.otf", 0, 400, "Latn"),
         ("NotoSansArabic.ttf", 0, 400, "Arab"), ("NotoSansArabic.ttf", 0, 700, "Arab"), ("NotoNaskhArabic.ttf", 0, 400, "Arab"), ("NotoNastaliqUrdu.ttf", 0, 400, "Arab"),
         ("NotoSansHebrew.ttf", 0, 400, "Hebr"), ("NotoSerifHebrew.ttf", 0, 400, "Hebr"), ("NotoSansCJK-VF.otf.ttc", 0, 500, "Hani Hira Hang Latn"), ("NotoColorEmoji.ttf", 0, 400, "Zyyy"),
         ("NotoSansThai.ttf", 0, 400, "Thai"), ("NotoSerifThai.ttf", 0, 400, "Thai"), ("NotoSansLao.ttf", 0, 400, "Laoo"), ("NotoSansEthiopic.ttf", 0, 400, "Ethi"), ("NotoSansArmenian.ttf", 0, 400, "Armn"),
         ("NotoSansNKo.ttf", 0, 400, "Nkoo"), ("NotoSansSyriac.ttf", 0, 400, "Syrc"),
         ("NotoSansDevanagari.ttf", 0, 400, "Deva"), ("NotoSansDevanagari.ttf", 0, 700, "Deva"), ("NotoSerifDevanagari.ttf", 0, 400, "Deva"), ("FreeSans.otf", 0, 400, "Deva Latn"), ("NotoSansBengali.ttf", 0, 400, "Beng"), ("NotoSansTamil.ttf", 0, 400, "Taml"),
         ("NotoSansTelugu.ttf", 0, 400, "Telu"), ("NotoSansGujarati.ttf", 0, 400, "Gujr"), ("NotoSansGurmukhi.ttf", 0, 400, "Guru"), ("NotoSansKannada.ttf", 0, 400, "Knda"), ("NotoSansMalayalam.ttf", 0, 400, "Mlym"), ("NotoSansOriya.ttf", 0, 400, "Orya"),
         ("NotoSansKhmer.ttf", 0, 400, "Khmr"), ("NotoSansMyanmar.ttf", 0, 400, "Mymr"), ("NotoSerifTibetan.ttf", 0, 400, "Tibt"), ("NotoSansSinhala.ttf", 0, 400, "Sinh")]
RTL = {"Arab", "Hebr", "Syrc", "Nkoo"}

def noise(script, rnd): # random words in the letters of the samples
    letters = [c for t in TEXTS[script] for c in t if c != " "]
    return "".join(rnd.choice(letters) if rnd.random() > .15 else " " for _ in range(rnd.randint(3, 14)))

def shape(probe, only):
    total = wrong = 0
    for name, index, weight, scripts in SHAPE:
        path = font(name)
        if only not in name and only not in scripts: continue
        if not path: print("missing", name); continue
        probe.ask(f"F {path} {index} {weight}")
        blob = hb.Blob.from_file_path(path)
        hf = hb.Font(hb.Face(blob, index))
        if any(a.tag == "wght" for a in hf.face.axis_infos): hf.set_variations({"wght": weight})
        for sc in scripts.split():
            if only not in name and only != sc: continue
            rnd = random.Random(7)
            texts = [w for t in TEXTS[sc] for w in ([t] + t.split())] + [noise(sc, rnd) for _ in range(int(os.environ.get("NOISE", 60)))]
            miss = 0
            for t in texts:
                buf = hb.Buffer()
                buf.add_str(t)
                buf.script = sc; buf.direction = "rtl" if sc in RTL else "ltr"; buf.language = "en"
                hb.shape(hf, buf)
                want = [(i.codepoint, i.cluster, p.x_advance, p.x_offset, p.y_offset) for i, p in zip(buf.glyph_infos, buf.glyph_positions)]
                r = probe.ask(f"S {sc} {int(sc in RTL)} " + " ".join(f"{i}:{ord(c):x}" for i, c in enumerate(t)))
                got = [tuple(int(float(v)) for v in g.split(",")) for g in r.split()]
                same = [w[0] for w in want] == [g[0] for g in got] and all(abs(w[k] - g[k]) <= 1 for w, g in zip(want, got) for k in (2, 3, 4))
                total += 1
                if not same:
                    miss += 1
                    if miss <= int(os.environ.get("SHOW", 2)): print(f"  {name} {sc} {t!r}\n    hb   {want}\n    ours {got}")
            wrong += miss
            print(f"{name} {weight} {sc}: {len(texts)} texts, {miss} differ")
    print(f"{total} texts, {wrong} differ")

probe = Probe(sys.argv[1])
{"outlines": outlines, "shape": shape}[sys.argv[2]](probe, sys.argv[3] if len(sys.argv) > 3 else "")
