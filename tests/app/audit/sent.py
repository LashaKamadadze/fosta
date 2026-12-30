#!/usr/bin/env python3
"""What a script of the audit promises about the letters it wrote with `source`:
  #= letter.eml html has REGEX      also: text, subject, header, files; `lacks` for the opposite
"""
import email, email.policy, pathlib, re, sys

def parts(path):
    m = email.message_from_bytes(pathlib.Path(path).read_bytes(), policy=email.policy.default)
    r = {'html': '', 'text': '', 'files': '', 'subject': str(m['subject'] or ''), 'header': '\n'.join(f'{k}: {v}' for k, v in m.items())}
    for p in m.walk():
        t = p.get_content_type()
        if p.get_filename() or p.get('content-id') or not t.startswith(('text/', 'multipart/')):
            r['files'] += f"{t} {p.get_filename()} {p.get('content-id', '')} {p.get_content_disposition()} {len(p.get_payload(decode=True) or b'')}\n"
        elif t == 'text/html': r['html'] += p.get_content()
        elif t == 'text/plain': r['text'] += p.get_content()
    return r

bad = 0
if len(sys.argv) > 2 and sys.argv[2] == 'show':
    for k, v in parts(sys.argv[1]).items(): print(f'== {k}\n{v}')
    sys.exit()
for n, line in enumerate(open(sys.argv[1], encoding='utf-8'), 1):
    m = re.match(r'#= (\S+) (html|text|subject|header|files) (has|lacks) (.*)', line)
    if not m: continue
    got = parts(m[1])[m[2]]
    if bool(re.search(m[4], got, re.S)) != (m[3] == 'has'):
        print(f'{sys.argv[1]}:{n}: the {m[2]} of {m[1]} {"lacks" if m[3] == "has" else "has"} {m[4]}'); bad = 1
sys.exit(bad)
