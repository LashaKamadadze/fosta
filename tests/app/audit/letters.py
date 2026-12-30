#!/usr/bin/env python3
"""Writes the letters of files/ that the audit opens: every script and emoji, every kind of
picture (G07), CSS (R02), plain text (R03), links and receipts (R06, R07, R16).
  python3 -B letters.py PICTURES     a directory with a.png base.jpg prog.jpg anim.gif lossy.webp less.webp a.svg a.bmp"""
import base64, pathlib, sys
from email.message import EmailMessage
here = pathlib.Path(__file__).parent / 'files'; pics = pathlib.Path(sys.argv[1])

def letter(name, subject, text=None, html=None, **head):
    m = EmailMessage()
    m['From'] = head.pop('sender', 'Test Press <press@example.net>'); m['To'] = 'Mariam Kobalia <mariam@kobalia.example>'
    m['Subject'] = subject; m['Date'] = 'Thu, 24 Dec 2026 12:00:00 +0400'; m['Message-ID'] = f'<{name}@example.net>'
    for k, v in head.items(): m[k.replace('_', '-')] = v
    if text is not None: m.set_content(text)
    if html is not None: (m.add_alternative if text is not None else m.set_content)(html, subtype='html')
    return m
def save(name, m): (here / f'{name}.eml').write_bytes(m.as_bytes())

save('scripts', letter('scripts', 'Every script', html='''<table cellpadding=6 style="font-size:20px">
<tr><td>Kerning</td><td>AVATAR To Wa LT Yo fi ffi</td></tr>
<tr><td>Georgian</td><td>საქართველო, ფოსტა ᲤᲝᲡᲢᲐ</td></tr>
<tr><td>Cyrillic</td><td>Съешь же ещё этих мягких булок</td></tr>
<tr><td>Greek</td><td>Ξεσκεπάζω την ψυχοφθόρα βδελυγμία</td></tr>
<tr><td>CJK</td><td>漢字とかな 한국어 简体中文 繁體</td></tr>
<tr><td>Arabic</td><td>السلام عليكم ورحمة الله</td></tr>
<tr><td>Hebrew</td><td>שלום עולם</td></tr>
<tr><td>Mixed</td><td>The word العربية means 123 in בעברית ok (fine).</td></tr>
<tr><td>Hindi, Thai</td><td>नमस्ते दुनिया, สวัสดีชาวโลก</td></tr>
<tr><td>Emoji</td><td>😀 👍🏽 👩‍👩‍👧‍👦 👩🏿‍🚀 🇬🇪 🏴󠁧󠁢󠁳󠁣󠁴󠁿 ❤️ 1️⃣ 🏳️‍🌈</td></tr>
<tr><td>Marks</td><td>é ñ Å ệ (e + U+0301: é)</td></tr></table>
<p dir=rtl>هذه فقرة كاملة تبدأ من اليمين، وفيها كلمة Fosta ورقم 2026.</p>'''))

m = letter('pictures', 'Every picture', html='<p>PNG, JPEG, progressive JPEG</p>' + ''.join(f'<img src="cid:{n}" alt="{n}" width=160 height=100> ' for n in ('a.png', 'base.jpg', 'prog.jpg')) +
           '<p>GIF, WebP, lossless WebP</p>' + ''.join(f'<img src="cid:{n}" alt="{n}" width=160 height=100> ' for n in ('anim.gif', 'lossy.webp', 'less.webp')) +
           '<p>SVG, BMP, a data address</p>' + ''.join(f'<img src="cid:{n}" alt="{n}" width=160 height=100> ' for n in ('a.svg', 'a.bmp')) +
           f'<img src="data:image/png;base64,{base64.b64encode((pics / "a.png").read_bytes()).decode()}" alt="data" width=160 height=100>')
types = {'png': 'png', 'jpg': 'jpeg', 'gif': 'gif', 'webp': 'webp', 'svg': 'svg+xml', 'bmp': 'bmp'}
for n in ('a.png', 'base.jpg', 'prog.jpg', 'anim.gif', 'lossy.webp', 'less.webp', 'a.svg', 'a.bmp'):
    m.add_related((pics / n).read_bytes(), 'image', types[n.split('.')[1]], cid=f'<{n}>', filename=n, disposition='inline')
save('pictures', m)

save('css', letter('css', 'Every kind of CSS', html='''<style>.card{border:2px solid #23806B;border-radius:8px;padding:12px;margin:8px 0} .b{background:linear-gradient(90deg,#ffcb2e,#c8385a);padding:10px;color:#111}
#f{float:left;width:120px;height:70px;background:#2C5F93;color:#fff;margin:0 12px 8px 0;padding:6px} td,th{border:1px solid #888;padding:4px 8px} li::marker{color:#C8385A}</style>
<div class=card>A <b>bold</b>, <i>italic</i>, <u>underlined</u>, <s>struck</s>, <code>code</code> and <span style="display:inline-block;border:1px dashed red;padding:2px 6px">inline block</span>.</div>
<div class=b>A gradient behind text</div>
<div id=f>Floats left</div><p>Text runs around the box that floats, line after line, until it is past its lower edge, and then it uses the whole width of the letter again, as it should do.</p>
<div style="clear:both"></div>
<table style="border-collapse:collapse"><tr><th colspan=2>Two columns wide</th><th>C</th></tr><tr><td rowspan=2>Two rows</td><td>1</td><td align=right>2,50</td></tr><tr><td>3</td><td align=right>14,00</td></tr></table>
<ul><li>disc<ul><li>circle</li></ul></li></ul><ol start=3 type=a><li>c, the third</li><li>d</li></ol>
<div style="display:flex;gap:10px"><div style="background:#eee;padding:6px;flex:1">flex one</div><div style="background:#ddd;padding:6px;flex:2">flex two, twice as wide</div></div>
<blockquote style="border-left:3px solid #ccc;padding-left:10px">Quoted</blockquote><pre>pre   keeps
  spaces</pre><p style="text-align:center">centre</p><p style="text-align:right">right</p>'''))

m = letter('plain', 'Plain text', text='x')
m.set_payload('''This is one paragraph that was broken by \r\nthe program that sent it, and flows again \r\nwhen it is read.\r\n\r\nA link: https://example.net/a?b=1&utm_source=news and a@example.net.\r\n\r\n> first level\r\n>> second level\r\n>>> third level\r\n> first again\r\n\r\nMy answer.\r\n-- \r\nThe signature\r\nTest Press\r\n''')
del m['Content-Type']; m['Content-Type'] = 'text/plain; charset=utf-8; format=flowed'
save('plain', m)

save('links', letter('links', 'Links and a receipt', html='''<p><a href="https://shop.example.net/kiln?id=7&utm_source=letter&utm_medium=email&fbclid=abc123&gclid=zz">The kiln</a></p>
<p><a href="https://evil.example.org/login">www.paypal.com</a></p><p><a href="&#104;ttps://evil.example.org/x">https://www.paypal.com/login</a></p>
<p><a href="javascript:alert(1)">Script</a> <a href="file:///etc/passwd">File</a></p>''', Disposition_Notification_To='press@example.net',
    List_Unsubscribe='<https://localhost:1/u?x=1>, <mailto:leave@example.net>', List_Unsubscribe_Post='List-Unsubscribe=One-Click'))
