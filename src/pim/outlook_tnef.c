// winmail.dat: [MS-OXTNEF]. Attributes one after the other; most of what counts lies in three of them, as lists of properties.
#include "pim/outlook.h"

typedef struct { const u8 *p, *end; bool cut; } Rd;
static const u8 *take(Rd *r, size_t n) { // NULL: not so much is left, and from then on nothing is
    if ((size_t)(r->end - r->p) < n) { r->p = r->end; r->cut = true; return NULL; }
    const u8 *at = r->p;
    r->p += n;
    return at;
}
static bool number(Rd *r, u32 *v) { const u8 *p = take(r, 4); *v = p ? le32(p) : 0; return p; }

static size_t size_of(u32 type) { // of the kinds that have one, with what fills it up to four; 0: it says itself how long it is
    switch (type) {
    case 0x02: case 0x03: case 0x04: case 0x0A: case 0x0B: return 4;
    case 0x05: case 0x06: case 0x07: case 0x14: case 0x40: return 8;
    case 0x48: return 16;
    default: return 0;
    }
}
static bool letter_within(Outlook *o, const u8 *p, size_t n, Item *file, int depth) {
    static const u8 LETTER[16] = {7, 3, 2, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
    if (n < 16 || memcmp(p, LETTER, 16)) return false;
    Item *in = depth < OUTLOOK_DEEP ? item_new(o) : NULL;
    if (in && tnef_read(o, p + 16, n - 16, in, depth + 1)) file->inside = in; else o->lost = true;
    return true;
}
static void props_read(Outlook *o, Rd *r, Item *it, int depth) {
    u32 count, tag, how, name, values;
    if (!number(r, &count)) return;
    for (; count-- && number(r, &tag);) {
        const u32 type = tag & 0xFFFF;
        PropSet set = SET_PLAIN;
        u32 id = tag >> 16;
        if (id >= 0x8000) {
            const u8 *guid = take(r, 16);
            if (!guid || !number(r, &how) || !number(r, &name)) return;
            set = prop_set(guid), id = name;
            if (how) set = SET_OTHER, id = 0, take(r, ((size_t)name + 3) & ~(size_t)3); // by a word
        }
        const u32 one = type & 0xFFF;
        const size_t fixed = size_of(one);
        const bool many = type & 0x1000;
        values = 1;
        if ((many || !fixed) && type > 1 && !number(r, &values)) return;
        if (type <= 1) continue; // nothing
        for (u32 i = 0; i < values; i++) {
            if (r->p >= r->end) { r->cut = true; return; }
            u32 n = (u32)fixed;
            if (!fixed && !number(r, &n)) return;
            const u8 *p = take(r, n);
            if (!p) return;
            take(r, MIN((4 - n % 4) % 4, (size_t)(r->end - r->p)));
            if (i) continue; // of several the first
            if (one == 0x0D && set == SET_PLAIN && id == 0x3701 && letter_within(o, p, n, it, depth)) continue;
            if (one == 0x0D && n >= 16) item_prop(it, set, id, one, p + 16, n - 16); // before it stands what kind of object it is
            else item_prop(it, set, id, one, p, n);
        }
    }
}
static void props(Outlook *o, Rd *r, Item *it, int depth) { props_read(o, r, it, depth); o->lost |= r->cut; }
bool tnef_read(Outlook *o, const u8 *p, size_t n, Item *it, int depth) {
    if (n < 6 || le32(p) != 0x223E9F78) return false;
    Rd r = {p + 6, p + n};
    Item *file = NULL;
    u32 id, len, rows;
    while (r.p < r.end) {
        const u8 *level = take(&r, 1);
        while (level < r.end && (!*level || *level == '\r' || *level == '\n')) level++;
        if (level == r.end) break; // filled up
        level = r.p - 1;
        if (*level > 2 || !number(&r, &id) || !number(&r, &len)) { r.cut = true; break; }
        Rd in = {r.p, r.p + MIN((size_t)len, (size_t)(r.end - r.p))};
        const size_t k = (size_t)(in.end - in.p);
        take(&r, k);
        const u8 *sum = take(&r, 2);
        u32 is = 0;
        for (size_t i = 0; i < k; i++) is += in.p[i];
        r.cut |= k < len || !sum || le16(sum) != (is & 0xFFFF);
        if (id == 0x00069002) { if ((file = item_new(o))) { file->codepage = it->codepage; vec_push(&it->files, file); } else o->lost = true; continue; } // a file begins
        switch (id) {
        case 0x00069007: if (k >= 4) it->codepage = (int)MIN(le32(in.p), 100000); break;
        case 0x00078008: item_prop(it, SET_PLAIN, 0x001A, 0x1E, in.p, k); break; // what it is
        case 0x00018004: item_prop(it, SET_PLAIN, 0x0037, 0x1E, in.p, k); break;
        case 0x0002800C: item_prop(it, SET_PLAIN, 0x1000, 0x1E, in.p, k); break;
        case 0x00069003: props(o, &in, it, depth); break;
        case 0x00069004:
            number(&in, &rows);
            for (; rows && in.p < in.end; rows--) {
                Item *who = item_new(o);
                if (!who) break;
                who->codepage = it->codepage;
                vec_push(&it->people, who);
                props(o, &in, who, depth);
            }
            o->lost |= rows || in.cut;
            break;
        case 0x0006800F: if (file) item_prop(file, SET_PLAIN, 0x3701, 0x102, in.p, k); break;
        case 0x00018010: if (file) item_prop(file, SET_PLAIN, 0x3704, 0x1E, in.p, k); break;
        case 0x00069005: if (file) props(o, &in, file, depth); break;
        default: break;
        }
    }
    o->lost |= r.cut;
    return true;
}
