"""In the letters DIR/NAME.eml: so many pictures, none of them with a word of the camera or of the place, and the text carries none itself. NAME=FILE: one of them is that file, as it is.   places_gone.py DIR NAME:COUNT NAME=FILE ..."""
import email, re, sys
HEADS = (b"\xff\xd8\xff", b"\x89PNG", b"II*\0", b"MM\0*", b"GIF8", b"\0\0\0\x0cJXL ")
WORDS = (b"GPS", b"Tbilisi", b"41.7151", b"Testcam", b"2026:05:01", b"Hello", b"Ana\0", b"\0\0\x05\x4f\0\0\0\x19", b"\x4f\x05\0\0\x19\0\0\0")  # the last two: 54.36 seconds, 1359/25, as Exif has it
bad = 0
for what in sys.argv[2:]:
    name, sign, rest = re.match(r"(\w+)([:=])(.+)", what).groups()
    with open(f"{sys.argv[1]}/{name}.eml", "rb") as f: m = email.message_from_bytes(f.read())
    parts = [(p, p.get_payload(decode=True) or b"") for p in m.walk() if not p.is_multipart()]
    photos = [(p, d) for p, d in parts if d.startswith(HEADS) or d[4:8] == b"ftyp"]
    if sign == "=":
        with open(f"{sys.argv[1]}/{rest}", "rb") as f: own = f.read()
        if not any(d == own for _, d in photos): bad += 1; print(name, "does not have", rest, "as it is")
        continue
    if len(photos) < int(rest): bad += 1; print(name, "has", len(photos), "pictures, not", rest)
    bad += sum(b"data:image" in d.lower() for p, d in parts if p.get_content_type() == "text/html")
    for p, d in photos:
        for w in WORDS:
            if w in d: bad += 1; print(name, p.get_filename(), "has in it", w)
sys.exit(bad != 0)
