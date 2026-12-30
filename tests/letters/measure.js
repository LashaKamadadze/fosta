// Runs in Chromium: the words, pictures and boxes of the letter, as dump.c writes them for ours.
function family(list) { // as family_of in src/html/value.c
  const mono = /^(monospace|ui-monospace|courier|courier new|consolas|menlo|monaco|sfmono-regular|lucida console|andale mono)$/i;
  const serif = /^(serif|ui-serif|georgia|times|times new roman|garamond|eb garamond|palatino|palatino linotype|book antiqua|cambria|baskerville|didot|merriweather|playfair display|lora|bookman old style|constantia|hoefler text)$/i;
  const sans = /^(sans-serif|system-ui|arial|helvetica|helvetica neue|verdana|tahoma|calibri|aptos|segoe ui|roboto|inter|open sans|lato|trebuchet ms|geneva|-apple-system|blinkmacsystemfont|ubuntu|cantarell|montserrat|poppins|noto sans|google sans|sylfaen)$/i;
  for (let f of list.split(',')) {
    f = f.trim().replace(/^["']+|["']+$/g, '');
    if (mono.test(f)) return 1;
    if (serif.test(f)) return 2;
    if (sans.test(f)) return 0;
    if (/mono|code/i.test(f)) return 1;
    if (/serif/i.test(f) && !/sans/i.test(f)) return 2;
  }
  return -1;
}
function measure(fonts) {
  if (fonts) {
    const todo = [];
    (function down(e, parentList, now) {
      const list = getComputedStyle(e).fontFamily;
      if (list !== parentList) { const k = family(list); if (k >= 0) now = k; }
      todo.push([e, now]);
      for (const c of e.children) if (todo.length < 60000) down(c, list, now);
    })(document.body, '', 0);
    const tight = todo.map(([e, k]) => { // Inter is set a little tighter as it grows: text_style in css.c
      const s = getComputedStyle(e), z = parseFloat(s.fontSize), own = parseFloat(s.letterSpacing) || 0;
      return k === 0 ? own - z * Math.min(Math.max(z * 0.0008 - 0.004, 0), 0.02) : own; });
    todo.forEach(([e, k], i) => { if (e.style) { e.style.setProperty('font-family', fonts[k], 'important'); e.style.setProperty('letter-spacing', tight[i] + 'px', 'important'); } });
  }
  const out = {words: [], images: [], boxes: []}, r1 = v => Math.round(v * 10) / 10;
  const hex = c => { const m = c.match(/[\d.]+/g).map(Number); const a = m.length > 3 ? Math.round(m[3] * 255) : 255;
    return [a, m[0], m[1], m[2]].map(v => Math.round(v).toString(16).padStart(2, '0')).join(''); };
  const range = document.createRange(), walk = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
  const cjk = c => (c >= 0x2E80 && c < 0xA000) || (c >= 0xFF00 && c < 0xFFF0);
  let node, last = null, st = null;
  while ((node = walk.nextNode()) && out.words.length < 20000) {
    const s = node.data, el = node.parentElement;
    if (/^(style|script|title|option|noscript|textarea)$/i.test(el.tagName)) continue;
    if (el !== last) { last = el; st = getComputedStyle(el); }
    if (st.visibility === 'hidden') continue;
    let op = 1;
    for (let e = el; e; e = e.parentElement) op *= +getComputedStyle(e).opacity;
    if (op < 0.02) continue;
    const put = (a, b, r) => {
      let t = s.slice(a, b);
      if (st.textTransform === 'uppercase') t = t.toUpperCase();
      if (st.textTransform === 'lowercase') t = t.toLowerCase();
      if (st.textTransform === 'capitalize') t = t.replace(/^[^\p{L}]*\p{L}/u, m => m.toUpperCase());
      out.words.push({t, x: r1(r.left + scrollX), y: r1(r.top + scrollY), w: r1(r.width), h: r1(r.height), size: parseFloat(st.fontSize), weight: +st.fontWeight, c: hex(st.color)});
    };
    for (let i = 0; i < s.length;) {
      const c = s.codePointAt(i);
      if (c <= 32 || c === 0xA0) { i++; continue; }
      let j = i;
      if (cjk(c)) j++;
      else while (j < s.length) { const d = s.codePointAt(j); if (d <= 32 || d === 0xA0 || cjk(d)) break; j += d > 0xFFFF ? 2 : 1; }
      range.setStart(node, i); range.setEnd(node, j);
      const rs = range.getClientRects();
      if (rs.length === 1 || (rs.length > 1 && Math.abs(rs[0].top - rs[rs.length - 1].top) < 2)) { const b = range.getBoundingClientRect(); if (b.height && b.width) put(i, j, b); }
      else if (rs.length > 1) { // broken inside
        let a = i, top = null, box = null;
        for (let k = i; k < j; k++) {
          range.setStart(node, k); range.setEnd(node, k + 1);
          const b = range.getBoundingClientRect();
          if (!b.height) continue;
          if (top !== null && Math.abs(b.top - top) > 2) { put(a, k, box); a = k; box = null; }
          top = b.top;
          box = box ? new DOMRect(Math.min(box.left, b.left), box.top, Math.max(box.right, b.right) - Math.min(box.left, b.left), box.height) : b;
        }
        if (box) put(a, j, box);
      }
      i = j;
    }
  }
  const count = {};
  for (const e of document.body.getElementsByTagName('*')) {
    const tag = e.tagName.toLowerCase(), n = count[tag] = (count[tag] || 0) + 1;
    const b = e.getBoundingClientRect(), s = getComputedStyle(e);
    if (s.visibility === 'hidden') continue;
    if (tag === 'img') {
      if (!b.width || !b.height) continue;
      const pl = parseFloat(s.paddingLeft) + parseFloat(s.borderLeftWidth), pt = parseFloat(s.paddingTop) + parseFloat(s.borderTopWidth);
      out.images.push({src: (e.getAttribute('src') || '').slice(0, 120), n, x: r1(b.left + scrollX + pl), y: r1(b.top + scrollY + pt),
        w: r1(b.width - pl - parseFloat(s.paddingRight) - parseFloat(s.borderRightWidth)), h: r1(b.height - pt - parseFloat(s.paddingBottom) - parseFloat(s.borderBottomWidth)), there: e.naturalWidth > 0});
      continue;
    }
    if (out.boxes.length > 6000 || !b.width || !b.height || s.display === 'inline' || s.display === 'contents') continue;
    const edge = ['Top', 'Right', 'Bottom', 'Left'].some(k => parseFloat(s['border' + k + 'Width']) > 0 && s['border' + k + 'Style'] !== 'none' && !/, 0\)/.test(s['border' + k + 'Color']));
    if (!/, 0\)/.test(s.backgroundColor) || s.backgroundImage !== 'none' || edge || tag === 'table')
      out.boxes.push({id: tag + n, x: r1(b.left + scrollX), y: r1(b.top + scrollY), w: r1(b.width), h: r1(b.height), bg: hex(s.backgroundColor), edge: +edge});
  }
  out.w = Math.max(document.documentElement.scrollWidth, document.body.scrollWidth);
  out.h = document.body.getBoundingClientRect().bottom + scrollY;
  if (document.compatMode === 'BackCompat') { // there the body fills the window: where does its content end?
    out.h = 1;
    for (const e of document.body.children) out.h = Math.max(out.h, e.getBoundingClientRect().bottom + scrollY);
    range.selectNodeContents(document.body); out.h = Math.max(out.h, range.getBoundingClientRect().bottom + scrollY);
  }
  return out;
}
