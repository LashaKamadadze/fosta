#!/usr/bin/env python3
"""Asks Chromium whether the trees and boxes expected in tests/test_html.c are right.
html_verify.py CHROME-BINARY   (run from the top of the tree; prints what differs, then DONE)"""
import ast, html, json, re, subprocess, sys, tempfile

src = open('tests/test_html.c').read()
STR = r'"(?:[^"\\]|\\.)*"'
DIV = '"<div style=\'width:\\1px;height:\\2px\'></div>"'


def cstr(x):
    return ''.join(ast.literal_eval(q) for q in re.findall(STR, re.sub(r'D\((\d+), ?(\d+)\)', DIV, x)))


trees = [(cstr(a), cstr(b)) for a, b in re.findall(r'^    tree\((%s), (%s)\);' % (STR, STR), src, re.M)]
boxes, t = [], None
for line in src[src.index('static void test_layout'):src.index('static void test_dark')].split('\n'):
    m = re.match(r'    (?:const char \*)?t = (.*);$', line)
    if m:
        t = cstr(m.group(1))
    m = re.match(r'    box_is\((.*), (\d+), "(\w)", ([^,]+), ([^,]+), ([^,]+), ([^,]+)\);$', line)
    if m:
        boxes.append((t if m.group(1) == 't' else cstr(m.group(1)), int(m.group(2)), m.group(3),
                      [eval(v.replace('.f', '.')) for v in m.groups()[3:]]))
print(len(trees), 'trees,', len(boxes), 'boxes')
PAGE = r"""<!DOCTYPE html><meta charset=utf-8><body><pre id=out></pre><script>
const T=TREES,B=BOXES;let o='';
const strip=h=>h.replace(/<!--[\s\S]*?-->/g,'').replace(/<(script|style|svg)[^>]*>[\s\S]*?<\/\1>/g,'')
  .replace(/<(\w+)[^>]*>/g,'<$1>').replace(/&nbsp;/g,' ').replace(/&lt;/g,'<').replace(/&amp;/g,'&');
for(const [i,w] of T){const g=strip(new DOMParser().parseFromString(i,'text/html').body.innerHTML);
  if(g!==w)o+='TREE '+i+'\n  Chromium '+g+'\n  expected '+w+'\n';}
(async()=>{for(const [h,w,id,r] of B){const f=document.createElement('iframe');
  f.style.cssText='border:0;width:'+w+'px;height:900px';
  f.srcdoc=(h.startsWith('<!DOCTYPE')?'<!DOCTYPE html>':'')+'<style>body{margin:0}</style>'+
    h.replace('<!DOCTYPE html>','').replace(/cid:x/,'data:image/gif;base64,R0lGODlhAQABAAAAACw=');
  document.body.append(f);await new Promise(k=>f.onload=k);
  const b=f.contentDocument.getElementById(id).getBoundingClientRect(),g=[b.x,b.y,b.width,b.height];
  if(r.some((v,i)=>v>=0&&Math.abs(v-g[i])>0.6))o+='BOX '+id+' '+h+'\n  Chromium '+g+'\n  expected '+r+'\n';}
document.getElementById('out').textContent=o+'DONE';})();
</script>"""


def js(v):
    return json.dumps(v).replace('<', '\\u003c')


with tempfile.TemporaryDirectory() as tmp:
    with open(tmp + '/verify.html', 'w') as f:
        f.write(PAGE.replace('TREES', js(trees)).replace('BOXES', js(boxes)))
    dom = subprocess.run([sys.argv[1], '--headless', '--no-sandbox', '--disable-gpu', '--virtual-time-budget=5000',
                          '--user-data-dir=' + tmp + '/profile', '--host-resolver-rules=MAP * ~NOTFOUND', '--dump-dom',
                          'file://' + tmp + '/verify.html'], capture_output=True, text=True, timeout=60).stdout
m = re.search(r'<pre id="out">(.*?)</pre>', dom, re.S)
print(html.unescape(m.group(1)) if m else 'no answer from Chromium')
