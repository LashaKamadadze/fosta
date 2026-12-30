#!/usr/bin/env python3
# Makes the fixtures of test_image and test_pdf with other people's programs, and beside each
# one what those programs read from it (NAME.ref.gz: width, height, frames, then premultiplied BGRA).
# Needs, from nixpkgs: imagemagick libjpeg_turbo libwebp librsvg poppler-utils qpdf ghostscript,
# and python3 with pillow numpy reportlab pycairo.   python3 tests/media/make.py
import gzip, io, os, random, struct, subprocess, sys, tempfile
import cairo
import numpy as np
from PIL import Image, ImageDraw
from reportlab.pdfgen import canvas

OUT = os.path.dirname(os.path.abspath(__file__))
TMP = tempfile.mkdtemp()
random.seed(7)

def run(*a, **k): return subprocess.run(a, check=True, capture_output=True, **k).stdout
def tmp(n): return os.path.join(TMP, n)
def out(n): return os.path.join(OUT, n)
def ref(name, frames):
    raw = b''
    for im in frames:
        a = np.array(im.convert('RGBA')).astype(int)
        al = a[..., 3:4]
        a = np.concatenate([(a[..., :3] * al + 127) // 255, al], 2).astype(np.uint8)[..., [2, 1, 0, 3]]
        raw += a.tobytes()
    w, h = frames[0].size
    with open(out(name + '.ref.gz'), 'wb') as f:
        with gzip.GzipFile('', 'wb', 9, f, 0) as z: z.write(struct.pack('<III', w, h, len(frames)) + raw)
def magick(name): return Image.open(io.BytesIO(run('magick', out(name) + '[0]', 'PNG32:-')))

def source():
    w, h = 37, 29
    y, x = np.mgrid[0:h, 0:w]
    a = np.dstack([127 + 120 * np.sin(x / 5 + y / 9), 127 + 120 * np.cos(x / 8 - y / 4), (x * 7 + y * 3) % 256, 255 - (x * 6) % 256]).clip(0, 255).astype(np.uint8)
    im = Image.fromarray(a, 'RGBA')
    ImageDraw.Draw(im).rectangle([3, 3, 14, 9], fill=(200, 30, 40, 255))
    return im

def pictures():
    src = source()
    src.save(tmp('a.png')); src.convert('RGB').save(tmp('o.png')); src.convert('RGB').save(tmp('o.ppm')); src.convert('L').save(tmp('g.pgm'))
    for lace in ('none', 'Plane'):
        for ct, d in ((0, 1), (0, 4), (0, 16), (2, 8), (3, 2), (3, 8), (4, 8), (6, 8), (6, 16)):
            n = f'{lace[0].lower()}{ct}-{d}.png'
            pre = ['-colors', str(1 << d)] if ct == 3 else ['-colorspace', 'Gray', '-depth', str(d)] if ct in (0, 4) else []
            run('magick', tmp('a.png' if ct > 3 else 'o.png'), *pre, '-interlace', lace, '-define', f'png:color-type={ct}', '-define', f'png:bit-depth={d}', '-strip', out(n))
            ref(n, [magick(n)])
    def jpeg(n, *a, f='o.ppm'):
        open(out(n), 'wb').write(run('cjpeg', *a, tmp(f)))
        ref(n, [Image.open(io.BytesIO(run('djpeg', '-pnm', '-dct', 'int', out(n)))).convert('RGB')])
    for s in ('1x1', '2x1', '2x2', '1x2', '4x1'): jpeg(f's{s}.jpg', '-sample', s)
    jpeg('p2x2.jpg', '-progressive', '-sample', '2x2'); jpeg('restart.jpg', '-restart', '2B'); jpeg('gray.jpg', f='g.pgm'); jpeg('prestart.jpg', '-progressive', '-restart', '3B')
    run('magick', tmp('o.png'), '-orient', 'RightTop', '-strip', out('turned.jpg'))
    im = Image.open(tmp('o.png')); ex = Image.Exif(); ex[0x112] = 6; im.save(out('turned.jpg'), exif=ex, quality=95, subsampling=0)
    ref('turned.jpg', [Image.open(io.BytesIO(run('djpeg', '-pnm', '-dct', 'int', out('turned.jpg')))).convert('RGB').transpose(Image.Transpose.ROTATE_270)])
    run('magick', tmp('o.png'), '-colorspace', 'CMYK', '-strip', out('cmyk.jpg')); ref('cmyk.jpg', [Image.open(out('cmyk.jpg')).convert('RGB')])
    for n, a in (('24.bmp', ['BMP3']), ('rle8.bmp', ['-colors', '99', '-compress', 'RLE', 'BMP3']), ('4.bmp', ['-colors', '14', '-compress', 'None', 'BMP3']), ('1.bmp', ['-monochrome', 'BMP3']), ('565.bmp', ['-define', 'bmp:subtype=RGB565', 'BMP'])):
        run('magick', tmp('o.png'), *a[:-1], a[-1] + ':' + out(n)); ref(n, [magick(n)])
    run('magick', tmp('a.png'), '-resize', '16x16!', '-colors', '14', out('pal.ico')); ref('pal.ico', [magick('pal.ico')])
    src.resize((32, 32)).save(out('two.ico'), sizes=[(16, 16), (32, 32)]); ref('two.ico', [Image.open(out('two.ico'))])
    fs = []
    for i in range(6):
        f = Image.new('RGBA', (31, 23), (0, 0, 0, 0)); d = ImageDraw.Draw(f)
        for k in range(3):
            x, y = random.randrange(24), random.randrange(17)
            d.ellipse([x, y, x + random.randrange(5, 14), y + random.randrange(5, 14)], fill=tuple(random.randrange(256) for _ in range(3)) + (255,))
        fs.append(f)
    fs[0].save(out('moving.gif'), save_all=True, append_images=fs[1:], disposal=[1, 2, 3, 3, 1, 2], duration=[50, 100, 200, 70, 300, 40], loop=0)
    run('magick', out('moving.gif'), '-coalesce', 'PNG32:' + tmp('f%02d.png')); ref('moving.gif', [Image.open(tmp(f'f{i:02d}.png')) for i in range(6)])
    run('magick', tmp('o.png'), '-interlace', 'GIF', out('laced.gif')); ref('laced.gif', [magick('laced.gif')])
    def webp(n, *a, f='a.png'):
        run('cwebp', '-quiet', *a, tmp(f), '-o', out(n)); run('dwebp', '-quiet', out(n), '-o', tmp('w.png')); ref(n, [Image.open(tmp('w.png'))])
    webp('lossy.webp', '-q', '60', f='o.png'); webp('alpha.webp', '-q', '30', '-alpha_filter', 'best'); webp('simple.webp', '-nostrong', '-f', '70', '-sharpness', '3', f='o.png')
    webp('lossless.webp', '-lossless', '-m', '6'); run('magick', tmp('a.png'), '-colors', '4', tmp('p.png')); webp('palette.webp', '-lossless', f='p.png'); webp('low.webp', '-q', '2', '-segments', '4', f='o.png')
    run('gif2webp', '-quiet', '-mixed', '-kmax', '0', out('moving.gif'), '-o', out('moving.webp'))
    im = Image.open(out('moving.webp')); g = []
    for i in range(im.n_frames): im.seek(i); g.append(im.convert('RGBA').copy())
    ref('moving.webp', g)
    svg = '''<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="120" height="90" viewBox="0 0 240 180"><style>.a{fill:#c8385a;stroke:#000;stroke-width:3}#k&gt;rect,g.x circle{fill:teal}</style>
<defs><linearGradient id="g" x1="0" x2="1" y2="1"><stop offset="0" stop-color="red"/><stop offset=".5" stop-color="#ff0"/><stop offset="1" stop-color="blue" stop-opacity=".4"/></linearGradient><radialGradient id="r" fx=".3" fy=".3"><stop offset="0" stop-color="#fff"/><stop offset="1" stop-color="#23806b"/></radialGradient>
<clipPath id="c"><circle cx="40" cy="120" r="25"/></clipPath><mask id="m"><rect x="80" y="95" width="50" height="50" fill="url(#w)"/></mask><linearGradient id="w"><stop stop-color="#fff"/><stop offset="1"/></linearGradient><symbol id="s" viewBox="0 0 10 10"><path d="M5 0 10 10H0z"/></symbol></defs>
<rect class="a" x="10" y="10" width="50" height="30" rx="8"/><rect x="70" y="10" width="50" height="30" fill="url(#g)"/><circle cx="150" cy="26" r="18" fill="url(#r)"/><path d="M180 15 a 20 12 20 1 0 40 20 z" fill="gold" stroke="#000"/>
<path d="M10 60c15-20 30 20 45 0s20 30 30 10q10-20 20 0t20 0" fill="none" stroke="#2c5f93" stroke-width="6" stroke-linecap="round" stroke-dasharray="14 10"/><path d="M140 55l15 30 15-30 15 30" fill="none" stroke="#a94f35" stroke-width="7" stroke-linejoin="round"/>
<g clip-path="url(#c)"><rect x="10" y="95" width="60" height="50" fill="url(#g)"/></g><rect x="80" y="95" width="50" height="50" fill="#7b4a8e" mask="url(#m)"/><g opacity=".5"><rect x="140" y="95" width="30" height="30" fill="red"/><rect x="155" y="105" width="30" height="30" fill="#00f"/></g>
<g id="k" transform="translate(195 95) skewX(-15)"><rect width="25" height="20"/><g class="x"><circle cx="20" cy="35" r="10"/></g></g><use xlink:href="#s" x="10" y="150" width="25" height="25" fill="crimson"/><path fill-rule="evenodd" d="M60 150l10 28-26-17h32l-26 17z" fill="navy"/><polyline points="100 150 110 175 120 150 130 175" fill="none" stroke="currentColor" color="magenta"/></svg>'''.replace('&gt;', '>')
    open(out('shapes.svg'), 'w').write(svg); run('rsvg-convert', out('shapes.svg'), '-o', tmp('s.png')); ref('shapes.svg', [Image.open(tmp('s.png'))])

def documents():
    def pdf(n, width=240):
        run('pdftoppm', '-png', '-cropbox', '-scale-to-x', str(width), '-scale-to-y', '-1', '-singlefile', out(n), tmp('p')); ref(n, [Image.open(tmp('p.png')).convert('RGB')])
    s = cairo.PDFSurface(tmp('c.pdf'), 300, 380); x = cairo.Context(s)
    x.set_source_rgb(.95, .95, .9); x.paint(); x.select_font_face('Liberation Sans', 0, 1); x.set_font_size(24); x.set_source_rgb(.1, .1, .4); x.move_to(15, 35); x.show_text('Invoice 2026-0412')
    x.select_font_face('Liberation Serif'); x.set_font_size(12); x.move_to(15, 55); x.show_text('Fluffy affinities: 1 204,50 € for Ångström'); x.move_to(15, 70); x.show_text('Second line, café')
    g = cairo.LinearGradient(15, 80, 150, 150); g.add_color_stop_rgba(0, 1, 0, 0, 1); g.add_color_stop_rgba(1, 0, 0, 1, .1); x.rectangle(15, 80, 130, 70); x.set_source(g); x.fill()
    r = cairo.RadialGradient(210, 105, 8, 220, 115, 40); r.add_color_stop_rgb(0, 1, 1, 1); r.add_color_stop_rgb(1, .1, .5, .3); x.arc(220, 115, 40, 0, 7); x.set_source(r); x.fill()
    x.push_group(); x.set_source_rgb(1, .5, 0); x.rectangle(30, 170, 80, 50); x.fill(); x.set_source_rgb(0, .5, 1); x.rectangle(70, 190, 80, 50); x.fill(); x.pop_group_to_source(); x.paint_with_alpha(.5)
    su = cairo.ImageSurface(cairo.FORMAT_ARGB32, 16, 16); y = cairo.Context(su); y.set_source_rgba(.8, .2, .3, 1); y.arc(8, 8, 6, 0, 7); y.fill(); p = cairo.SurfacePattern(su); p.set_extend(cairo.EXTEND_REPEAT); x.rectangle(170, 170, 110, 80); x.set_source(p); x.fill()
    x.set_line_width(8); x.set_line_join(cairo.LINE_JOIN_ROUND); x.set_source_rgb(0, 0, 0); x.set_dash([20, 12]); x.move_to(30, 270); x.line_to(80, 350); x.line_to(130, 270); x.stroke()
    x.set_operator(cairo.OPERATOR_MULTIPLY); x.set_source_rgb(.9, .9, 0); x.rectangle(60, 280, 200, 40); x.fill(); s.finish()
    run('qpdf', '--deterministic-id', tmp('c.pdf'), out('cairo.pdf')); pdf('cairo.pdf')
    c = canvas.Canvas(tmp('r.pdf'), pagesize=(300, 300), invariant=1)
    source().save(tmp('a.png')); source().convert('RGB').save(tmp('o.jpg'), quality=95); source().convert('P').save(tmp('p.png'))
    c.drawImage(tmp('a.png'), 20, 180, 120, 100, mask='auto'); c.drawImage(tmp('o.jpg'), 160, 180, 120, 100); c.drawImage(tmp('p.png'), 20, 60, 120, 100)
    c.setFillColorCMYK(0, .9, .8, 0); c.rect(160, 60, 50, 100, fill=1); q = c.beginPath(); q.circle(250, 110, 30); c.saveState(); c.clipPath(q, stroke=1); c.setFillColorRGB(0, .4, .6); c.rect(220, 80, 30, 60, fill=1); c.restoreState(); c.rotate(10); c.rect(60, 5, 200, 20); c.save()
    run('qpdf', '--object-streams=generate', '--deterministic-id', tmp('r.pdf'), out('images.pdf')); pdf('images.pdf')
    for n, a in (('rc4', ['128', '--use-aes=n']), ('aes128', ['128', '--use-aes=y']), ('aes256', ['256'])):
        run('qpdf', '--allow-weak-crypto', '--static-id', '--static-aes-iv', '--encrypt', '', 'owner', *a, '--', out('cairo.pdf'), out(n + '.pdf'))
    d = open(out('cairo.pdf'), 'rb').read(); open(out('broken.pdf'), 'wb').write(d[:d.rindex(b'xref')].replace(b'startxref', b'startwhat') + b'garbage')
    big = source().resize((400, 300)).convert('1'); big.save(tmp('f.tif'), compression='group4'); run('magick', tmp('f.tif'), '-compress', 'Group4', out('fax.pdf')); ref('fax.pdf', [big.convert('RGB')])

pictures()
documents()
