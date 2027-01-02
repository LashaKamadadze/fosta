"""The letters of these tests have fixed dates, and a list goes by the date: some days later they lie somewhere below, out of sight. So they are brought as if they had come today, as far apart as they are.   today.py FROM TO"""
import datetime, email.utils, glob, os, re, sys
src, to = sys.argv[1:3]
letters = {f: open(f, "rb").read() for f in glob.glob(f"{src}/*.eml")}
at = {f: re.search(rb"^Date: *(.+?)\r?$", b, re.M | re.I) for f, b in letters.items()}
when = {f: email.utils.parsedate_to_datetime(m.group(1).decode()) for f, m in at.items() if m}
of = lambda f: re.split(r"[-.]", os.path.basename(f))[0]  # the script it is for: the letter of another one, with a younger date, must not push it down
later = {n: datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(minutes=1) - max(w for f, w in when.items() if of(f) == n) for n in {of(f) for f in when}}
os.makedirs(to, exist_ok=True)
for f, b in letters.items():
    if at[f]: b = b[:at[f].start(1)] + email.utils.format_datetime((when[f] + later[of(f)]).astimezone()).encode() + b[at[f].end(1):]
    with open(f"{to}/{os.path.basename(f)}", "wb") as o: o.write(b)
