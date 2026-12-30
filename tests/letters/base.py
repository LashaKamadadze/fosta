"""The collection's ground: pictures drawn here, a MIME writer, the list of letters.
Every company, person and address is invented. Letters are written as the common makers write them."""
import base64, os, quopri, re

LETTERS = []


class Letter:
    def __init__(self, name, family, html=None, text=None, subject=None, frm="Tamta Office <office@tamta.example>", charset="utf-8", cte="qp",
                 flowed=False, delsp=False, amp=None, ics=None, attach=(), headers=(), raw=None, note="", order=("text", "html")):
        self.__dict__.update({k: v for k, v in locals().items() if k != "self"})
        self.subject = subject or name.replace("-", " ").capitalize()
        assert not any(l.name == name for l in LETTERS), name
        LETTERS.append(self)


def L(name, family, html=None, **k):
    return Letter(name, family, html, **k)


# ── MIME ────────────────────────────────────────────────────────
def enc_word(s):
    return s if s.isascii() else "=?utf-8?B?" + base64.b64encode(s.encode()).decode() + "?="


def head_addr(s):
    m = re.match(r"(.*) (<.*>)$", s)
    return f"{enc_word(m[1])} {m[2]}" if m else s


def body(data, cte):
    if cte == "qp":
        return quopri.encodestring(data.replace(b"\r\n", b"\n")).replace(b"\n", b"\r\n")
    if cte == "base64":
        return re.sub(rb"(.{76})", rb"\1\r\n", base64.b64encode(data)) + b"\r\n"
    return re.sub(rb"\r?\n", b"\r\n", data)


CTE = {"qp": "quoted-printable", "base64": "base64", "7bit": "7bit", "8bit": "8bit"}
TYPES = {"png": "image/png", "jpg": "image/jpeg", "gif": "image/gif", "webp": "image/webp", "svg": "image/svg+xml", "pdf": "application/pdf",
         "ics": "text/calendar", "txt": "text/plain", "zip": "application/zip", "docx": "application/vnd.openxmlformats-officedocument.wordprocessingml.document"}


def part(kind, data, cte="qp", extra=""):
    return f"Content-Type: {kind}\r\nContent-Transfer-Encoding: {CTE[cte]}\r\n{extra}\r\n".encode() + body(data, cte)


def multi(kind, parts, n, more=""):
    b = f"----=_Part_{n}_Letters"
    return f'Content-Type: multipart/{kind}; boundary="{b}"{more}\r\n\r\n'.encode() + b"".join(b"--" + b.encode() + b"\r\n" + p + b"\r\n" for p in parts) + b"--" + b.encode() + b"--\r\n"


def eml(l, img_dir):
    if l.raw is not None:
        return l.raw if isinstance(l.raw, bytes) else l.raw.replace("\n", "\r\n").encode()
    parts = []
    if l.text is not None:
        t = f'text/plain; charset="{l.charset}"' + ("; format=flowed" if l.flowed else "") + ("; delsp=yes" if l.delsp else "")
        parts.append(part(t, l.text.encode(l.charset, "replace") if isinstance(l.text, str) else l.text, l.cte))
    if l.amp:
        parts.append(part("text/x-amp-html; charset=utf-8", l.amp.encode(), "qp"))
    if l.html is not None:
        h = l.html.encode(l.charset, "xmlcharrefreplace") if isinstance(l.html, str) else l.html
        p = part(f'text/html; charset="{l.charset}"', h, l.cte)
        cids = list(dict.fromkeys(re.findall(r"cid:([A-Za-z0-9_.@$-]+)", h.decode("latin-1"))))
        if cids:
            pics = []
            for c in cids:
                f = c.split("@")[0]
                try:
                    data = open(os.path.join(img_dir, f), "rb").read()
                except FileNotFoundError:
                    continue
                pics.append(part(TYPES.get(f.rsplit(".", 1)[-1], "image/png") + f'; name="{f}"', data, "base64", f"Content-ID: <{c}>\r\nContent-Disposition: inline; filename=\"{f}\"\r\n"))
            if pics:
                p = multi("related", [p] + pics, 3)
        parts.append(p)
    if l.ics:
        parts.append(part('text/calendar; charset="utf-8"; method=REQUEST', l.ics.replace("\n", "\r\n").encode(), "qp"))
    out = parts[0] if len(parts) == 1 else multi("alternative", parts, 2)
    if l.attach:
        out = multi("mixed", [out] + [part(TYPES.get(n.rsplit(".", 1)[-1], "application/octet-stream") + f'; name="{n}"', d, "base64", f'Content-Disposition: attachment; filename="{n}"\r\n') for n, d in l.attach], 1)
    head = [("From", head_addr(l.frm)), ("To", "Mariam Kobalia <mariam@kobalia.example>"), ("Subject", enc_word(l.subject)), ("Date", "Fri, 18 Dec 2026 11:20:00 +0400"),
            ("Message-ID", f"<{l.name}@letters.example>"), ("MIME-Version", "1.0")] + list(l.headers)
    return "".join(f"{k}: {v}\r\n" for k, v in head).encode() + out


# ── Pictures ────────────────────────────────────────────────────
def pictures(d):
    from PIL import Image, ImageDraw, ImageFont, ImageFilter
    os.makedirs(d, exist_ok=True)
    if os.path.exists(d + "/done"):
        return
    font_file = os.popen("fc-match -f '%{file}' 'Inter Display:bold'").read()
    def font(n):
        return ImageFont.truetype(font_file, n)
    def save(im, name, **k):
        im.save(f"{d}/{name}", **k)
    def word(name, text, size, ink, wide=None, mark=None):
        f = font(size)
        w = int(f.getlength(text)) + size // 4
        gap = int(size * 1.35) if mark else 0
        im = Image.new("RGBA", (wide or w + gap, int(size * 1.4)), (0, 0, 0, 0))
        g = ImageDraw.Draw(im)
        if mark:
            g.ellipse((0, size * .2, size, size * 1.2), fill=mark)
            g.ellipse((size * .3, size * .5, size * .7, size * .9), fill=(0, 0, 0, 0))
        g.text((gap, size * .05), text, font=f, fill=ink)
        save(im, name)
    word("logo.png", "tamta", 44, "#0f766e", mark="#f59e0b")
    word("logo-black.png", "norberg", 44, "#111111")
    word("logo-white.png", "halden", 44, "#ffffff", mark="#ffffff")
    word("logo-gray.png", "ostrava", 40, "#5b6470")
    word("logo-blue.png", "quillpost", 40, "#1d4ed8", mark="#1d4ed8")
    word("wordmark-dark.png", "VERMEER & SØN", 30, "#1a1a1a")
    white = Image.open(d + "/logo-black.png")
    flat = Image.new("RGB", white.size, "#ffffff"); flat.paste(white, (0, 0), white); save(flat, "logo-onwhite.png")
    save(flat, "logo-onwhite.jpg", quality=88)
    def scene(name, w, h, sky, hill, sun, **k):
        im = Image.new("RGB", (w, h))
        g = ImageDraw.Draw(im)
        for y in range(h):
            t = y / h
            g.line((0, y, w, y), fill=tuple(int(a + (b - a) * t) for a, b in zip(sky[0], sky[1])))
        g.ellipse((w * .68, h * .16, w * .68 + h * .26, h * .42), fill=sun)
        for i, c in enumerate(hill):
            import math
            pts = [(x, h * (.55 + i * .13) + math.sin(x / w * (6 + i * 3) + i * 2) * h * .07) for x in range(0, w + 8, 8)]
            g.polygon(pts + [(w, h), (0, h)], fill=c)
        save(im, name, **k)
    scene("hero.jpg", 1200, 600, ((255, 196, 140), (255, 236, 210)), ("#c2703d", "#8a4b2a", "#4a2a1a"), "#fff3c4", quality=85)
    scene("hero2.jpg", 1200, 500, ((90, 140, 200), (220, 235, 245)), ("#7fa08a", "#4e7a62", "#23443a"), "#ffffff", quality=85)
    scene("wide.jpg", 1400, 300, ((40, 30, 80), (150, 90, 140)), ("#2c2050", "#1a1235"), "#ffd9a0", quality=85)
    scene("photo.webp", 900, 600, ((120, 170, 190), (240, 230, 210)), ("#8aa07f", "#566e50"), "#fff8dc", quality=80)
    scene("big.jpg", 3000, 2000, ((100, 150, 200), (230, 235, 240)), ("#68836f", "#3f5c4b", "#1f342b"), "#fffbe6", quality=80)
    for i, (a, b) in enumerate((("#f3e3d3", "#b45309"), ("#dbeafe", "#1e40af"), ("#dcfce7", "#166534"), ("#fae8ff", "#86198f")), 1):
        im = Image.new("RGB", (600, 600), a); g = ImageDraw.Draw(im)
        if i % 2: g.rounded_rectangle((170, 140, 430, 480), 40, fill=b); g.arc((220, 60, 380, 240), 180, 360, fill=b, width=22)
        else: g.ellipse((140, 180, 460, 500), fill=b); g.rectangle((270, 100, 330, 220), fill=b)
        save(im, f"product{i}.jpg", quality=88)
        im = Image.new("RGBA", (192, 192), (0, 0, 0, 0)); g = ImageDraw.Draw(im); g.ellipse((0, 0, 191, 191), fill=b); g.text((62, 40), "NTGA"[i - 1], font=font(90), fill=a); save(im, f"avatar{i}.png")
    for n, t, c in (("fb", "f", "#1877f2"), ("x", "x", "#000000"), ("ig", "o", "#c13584"), ("in", "in", "#0a66c2"), ("yt", "▸", "#ff0000")):
        im = Image.new("RGBA", (96, 96), (0, 0, 0, 0)); g = ImageDraw.Draw(im); g.rounded_rectangle((0, 0, 95, 95), 22, fill=c); g.text((28, 10), t, font=font(60), fill="#fff"); save(im, f"social-{n}.png")
        im = Image.new("RGBA", (96, 96), (0, 0, 0, 0)); g = ImageDraw.Draw(im); g.text((28, 10), t, font=font(60), fill="#222"); save(im, f"dark-{n}.png")
    import qrcode
    qrcode.make("https://tickets.example/K7Q2-88").convert("RGB").resize((300, 300)).save(d + "/qr.png")
    q = qrcode.make("https://tickets.example/K7Q2-88").convert("L"); t = Image.new("RGBA", q.size, (0, 0, 0, 0)); t.putdata([(0, 0, 0, 255) if v < 128 else (0, 0, 0, 0) for v in q.get_flattened_data()]); save(t, "qr-clear.png")
    im = Image.new("RGB", (420, 110), "#fff"); g = ImageDraw.Draw(im); x = 14; seed = 7
    while x < 400:
        seed = seed * 1103515245 + 12345 & 0x7fffffff; w = 2 + seed % 3 * 2; g.rectangle((x, 8, x + w - 1, 100), fill="#000"); x += w + 2 + (seed >> 8) % 3 * 2
    save(im, "barcode.png")
    im = Image.new("RGB", (560, 240), "#ffffff"); g = ImageDraw.Draw(im)
    for i, v in enumerate((60, 110, 90, 150, 130, 190, 170)): g.rectangle((30 + i * 75, 220 - v, 80 + i * 75, 220), fill="#2563eb" if i != 5 else "#f59e0b")
    save(im, "chart.png")
    im = Image.new("RGB", (600, 260), "#e8efe4"); g = ImageDraw.Draw(im)
    for a in ((0, 80, 600, 150), (200, 0, 260, 260), (0, 220, 600, 190), (430, 0, 400, 260)): g.line(a, fill="#fff", width=14)
    g.ellipse((285, 100, 315, 130), fill="#dc2626"); save(im, "map.png")
    save(Image.new("RGBA", (1, 1), (0, 0, 0, 0)), "spacer.gif"); save(Image.new("RGBA", (1, 1), (0, 0, 0, 0)), "pixel.gif")
    fr = []
    for i in range(6):
        im = Image.new("RGB", (240, 80), "#fef3c7"); g = ImageDraw.Draw(im); g.ellipse((10 + i * 34, 20, 50 + i * 34, 60), fill="#b45309"); fr.append(im)
    fr[0].save(d + "/moving.gif", save_all=True, append_images=fr[1:], duration=120, loop=0)
    im = Image.new("RGBA", (360, 120), (0, 0, 0, 0)); g = ImageDraw.Draw(im)
    g.line([(20, 90), (50, 20), (70, 95), (100, 40), (130, 80), (170, 50), (210, 85), (330, 45)], fill="#1a2a6c", width=5, joint="curve"); save(im, "sign.png")
    im = Image.new("RGB", (20, 200)); g = ImageDraw.Draw(im)
    for y in range(200): g.line((0, y, 20, y), fill=(230 - y // 4, 240 - y // 6, 250))
    save(im, "strip.png")
    im = Image.new("RGB", (40, 40), "#f3efe6"); g = ImageDraw.Draw(im); g.rectangle((0, 0, 19, 19), fill="#ece6d8"); g.rectangle((20, 20, 39, 39), fill="#ece6d8"); save(im, "tile.png")
    for n, c in (("star", "#f59e0b"), ("check", "#16a34a"), ("truck", "#374151"), ("gift", "#be185d")):
        im = Image.new("RGBA", (96, 96), (0, 0, 0, 0)); g = ImageDraw.Draw(im)
        if n == "star": g.regular_polygon((48, 50, 44), 5, fill=c)
        elif n == "check": g.line([(16, 52), (40, 76), (82, 24)], fill=c, width=14)
        elif n == "truck": g.rectangle((6, 28, 56, 66), outline=c, width=7); g.rectangle((56, 42, 88, 66), outline=c, width=7); g.ellipse((14, 58, 34, 78), fill=c); g.ellipse((62, 58, 82, 78), fill=c)
        else: g.rectangle((14, 40, 82, 86), outline=c, width=7); g.line((48, 40, 48, 86), fill=c, width=7); g.line((10, 40, 86, 40), fill=c, width=8)
        save(im, f"icon-{n}.png")
    open(d + "/icon.svg", "w").write('<svg xmlns="http://www.w3.org/2000/svg" width="48" height="48" viewBox="0 0 48 48"><rect width="48" height="48" rx="10" fill="#0f766e"/><path d="M12 25l8 8 16-18" fill="none" stroke="#fff" stroke-width="5"/></svg>')
    open(d + "/done", "w").write("1")


def img(name, host="img.tamta.example"):
    return f"https://{host}/m/{name}"
