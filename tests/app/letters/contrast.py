"""The contrast of every word on its ground, light and dark: prints those that are hard to read (python of tests/letters)."""
import os, sys; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + '/../../letters'); sys.dont_write_bytecode=True
import letters as L, numpy as np
from PIL import Image
from compare import ground, rgb
def lum(c):
    v=[(x/255/12.92 if x/255<=.03928 else ((x/255+.055)/1.055)**2.4) for x in c]; return .2126*v[0]+.7152*v[1]+.0722*v[2]
def con(a,b):
    a,b=lum(a),lum(b); return (max(a,b)+.05)/(min(a,b)+.05)
tot=0
for l in L.chosen([]):
    p=L.part_of(l); r={}
    for m in('light','dark'):
        d=L.loaded(f'{L.OUT}/ours/{p}-696-{m}.json'); px=np.asarray(Image.open(f'{L.OUT}/ours/{p}-696-{m}.png').convert('RGB')); o=[]
        for w in d['words'][:600]:
            g=ground(px,{**w,'x':w['x']+16,'y':w['y']+16}); 
            if w['y']+30>px.shape[0] or not g or w['size']<2: o.append((99,w,g)); continue
            al=int(w['c'][:2],16)/255; c=tuple(al*a+(1-al)*b for a,b in zip(rgb(w['c']),g)); o.append((con(c,g),w,g))
        r[m]=o
    seen=set()
    for (a,w,g),(b,v,h) in zip(r['light'],r['dark']):
        if b<4.5 and b<a*.8 or b<2.2:
            k=(w['c'],v['c'],h)
            if k in seen: continue
            seen.add(k); print(f"{l.name:30} {w['t'][:18]:18} light {a:4.1f} {w['c']} on {'%02x%02x%02x'%g if g else None}   dark {b:4.1f} {v['c']} on {'%02x%02x%02x'%h}")
    tot+=1
print(tot)
