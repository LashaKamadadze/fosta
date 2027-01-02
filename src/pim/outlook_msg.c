// .msg: [MS-OXMSG], a small file system ([MS-CFB]) with one stream for each long property and one for all short ones.
#include "pim/outlook.h"

enum { ENTRY = 128, NONE = -1 };
typedef struct {
    Outlook *o;
    const u8 *p; size_t n;       // the file
    size_t sector, small_sector; // bytes
    u32 *fat, *small_fat; size_t fats, small_fats;
    const u8 *dir; size_t entries;
    const u8 *small; size_t small_n; // where the small ones lie, together
    u32 least;                   // from this size on a stream has sectors of its own
} Files;

static const u8 *chain(Outlook *o, const Files *f, u32 at, size_t want, bool small, size_t *got) { // a stream, in one piece. Never longer than what holds it
    const size_t unit = small ? f->small_sector : f->sector, most = small ? f->small_n : f->n, links = small ? f->small_fats : f->fats;
    const u32 *fat = small ? f->small_fat : f->fat;
    const u8 *from = small ? f->small : f->p;
    *got = 0;
    want = MIN(want, most);
    if (!want || want > o->room) return NULL;
    u8 *out = arena_alloc(&o->mem, want);
    size_t n = 0;
    for (size_t i = 0; n < want && at < links && i <= links; i++, at = fat[at]) {
        const size_t begin = small ? at * unit : (at + (size_t)1) * unit;
        if (begin >= most) break;
        const size_t k = MIN(MIN(unit, want - n), most - begin);
        memcpy(out + n, from + begin, k);
        n += k;
    }
    o->room -= n;
    *got = n;
    o->lost |= n < want && at != 0xFFFFFFFE; // which says that nothing follows
    return out;
}
static const u8 *entry(const Files *f, int i) { return i >= 0 && (size_t)i < f->entries ? f->dir + (size_t)i * ENTRY : NULL; }
static void name_of(const u8 *e, char out[33]) { // all of them are plain letters
    int n = 0;
    for (int i = 0; e && i < 32 && le16(e + 2 * i); i++) { u32 c = le16(e + 2 * i); out[n++] = c < 128 ? (char)c : '?'; }
    out[n] = 0;
}
typedef Vec(int) Places;
static int by_name(const void *a, const void *b, void *dir) { return memcmp((const u8 *)dir + (size_t)*(const int *)a * ENTRY, (const u8 *)dir + (size_t)*(const int *)b * ENTRY, 64); }
static void children(const Files *f, int storage, Places *out) { // what lies in it, by name: people and files are numbered. Each is met once, whatever the links say
    const u8 *e = entry(f, storage);
    if (!e) return;
    u8 *seen = xcalloc(f->entries, 1);
    Places todo = {0};
    vec_push(&todo, (int)le32(e + 76));
    while (todo.n) {
        const int i = todo.v[--todo.n];
        if (!(e = entry(f, i)) || seen[i] || i == storage) { f->o->lost |= i != NONE; continue; }
        seen[i] = 1;
        if (e[66] == 1 || e[66] == 2) vec_push(out, i);
        vec_push(&todo, (int)le32(e + 68)); vec_push(&todo, (int)le32(e + 72));
    }
    if (out->n) qsort_r(out->v, (size_t)out->n, sizeof *out->v, by_name, (void *)f->dir);
    vec_free(&todo);
    free(seen);
}
static int child(const Files *f, const Places *all, const char *name) {
    char is[33];
    for (int i = 0; i < all->n; i++) { name_of(entry(f, all->v[i]), is); if (str_ieq(is, name)) return all->v[i]; }
    return NONE;
}
static const u8 *stream(Outlook *o, const Files *f, int i, size_t *n) {
    const u8 *e = entry(f, i);
    *n = 0;
    if (!e || e[66] != 2) return NULL;
    const u32 size = le32(e + 120);
    const u8 *p = chain(o, f, le32(e + 116), size, size < f->least, n);
    o->lost |= *n < size;
    return p;
}

// ── Properties ──────────────────────────────────────────────────
typedef struct { const u8 *guids, *entries; size_t guids_n, entries_n; } Names; // what the numbers from 0x8000 on stand for
static void prop_named(Outlook *o, Item *it, const Names *names, u32 tag, const void *p, size_t n) {
    PropSet set = SET_PLAIN;
    u32 id = tag >> 16;
    if (id >= 0x8000) {
        const size_t at = (id - 0x8000) * 8;
        if (at + 8 > names->entries_n) { o->lost = true; return; }
        const u32 kind = le16(names->entries + at + 4), guid = kind >> 1;
        if (kind & 1 || guid < 3) return; // by a word, or of the common ones
        if ((guid - 2) * 16 > names->guids_n) { o->lost = true; return; }
        set = prop_set(names->guids + (guid - 3) * 16), id = le32(names->entries + at);
    }
    item_prop(it, set, id, tag & 0xFFFF, p, n);
}
static void item_read(Outlook *o, const Files *f, int storage, const Names *names, size_t head, Item *it, int depth) { // head: how much stands before the short ones
    Places all = {0};
    children(f, storage, &all);
    size_t n;
    const u8 *p = stream(o, f, child(f, &all, "__properties_version1.0"), &n);
    for (size_t i = head; p && i + 16 <= n; i += 16) {
        const u32 tag = le32(p + i), type = tag & 0xFFFF;
        if (type == 0x1E || type == 0x1F || type == 0x102 || type == 0x0D || type == 0x48 || type & 0x1000) continue; // in streams of their own
        prop_named(o, it, names, tag, p + i + 8, 8);
    }
    const Prop *cp = item_find(it, SET_PLAIN, 0x3FFD);
    if (!cp && !it->codepage) cp = item_find(it, SET_PLAIN, 0x3FDE); // of the page, if the texts do not say it
    if (cp) it->codepage = (int)MIN(le32(cp->p), 100000);
    for (int i = 0; i < all.n; i++) {
        char name[33], tail;
        u32 tag;
        name_of(entry(f, all.v[i]), name);
        if (sscanf(name, "__substg1.0_%8x%c", &tag, &tail) == 1) {
            if (tag == 0x3701000D && entry(f, all.v[i])[66] == 1) { // a letter, or an object of another program
                Places within = {0};
                children(f, all.v[i], &within);
                const bool letter = child(f, &within, "__properties_version1.0") != NONE;
                Item *in = letter && depth < 2 * OUTLOOK_DEEP ? item_new(o) : NULL; // the file that it is counts as well
                o->lost |= letter && !in;
                vec_free(&within);
                if (in) item_read(o, f, all.v[i], names, 24, in, depth + 1), it->inside = in;
            } else if ((p = stream(o, f, all.v[i], &n))) prop_named(o, it, names, tag, p, n);
            continue;
        }
        const bool person = str_starts(name, "__recip_version1.0_#"), file = str_starts(name, "__attach_version1.0_#");
        Item *in = (person || file) && depth <= 2 * OUTLOOK_DEEP ? item_new(o) : NULL;
        if (!in) { o->lost |= person || file; continue; }
        in->codepage = it->codepage;
        item_read(o, f, all.v[i], names, 8, in, depth + 1);
        if (person) vec_push(&it->people, in); else vec_push(&it->files, in);
    }
    vec_free(&all);
}
bool cfb_read(Outlook *o, const u8 *p, size_t n, Item *it) {
    static const u8 MAGIC[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    if (n < 1536 || memcmp(p, MAGIC, 8)) return false;
    const u32 shift = le16(p + 30), small = le16(p + 32);
    if ((shift != 9 && shift != 12) || small < 4 || small > 9 || n > 1u << 30) return false;
    Files f = {.o = o, .p = p, .n = n, .sector = (size_t)1 << shift, .small_sector = (size_t)1 << small, .least = le32(p + 56)};
    // Which sectors hold the table of sectors: 109 stand at the beginning, the others in a list of their own
    const size_t each = f.sector / 4, sectors = n / f.sector + 1, tables = MIN((size_t)le32(p + 44), sectors / each + 1);
    f.fat = arena_alloc(&o->mem, tables * f.sector);
    const u8 *list = p + 76;
    size_t left = 109;
    u32 next = le32(p + 68);
    for (size_t t = 0, turns = 0; t < tables; t++, list += 4, left--) {
        if (!left) {
            const size_t at = (next + (size_t)1) * f.sector;
            if (at + f.sector > n || ++turns > sectors) break;
            list = p + at, left = each - 1, next = le32(p + at + f.sector - 4);
        }
        const size_t at = (le32(list) + (size_t)1) * f.sector;
        for (size_t k = 0; k < each; k++) f.fat[t * each + k] = at + f.sector <= n ? le32(p + at + 4 * k) : UINT32_MAX;
        f.fats = (t + 1) * each;
    }
    size_t dir_n, k;
    f.dir = chain(o, &f, le32(p + 48), n, false, &dir_n);
    f.entries = dir_n / ENTRY;
    if (!f.entries) return false;
    const u8 *links = chain(o, &f, le32(p + 60), (size_t)MIN(le32(p + 64), sectors) * f.sector, false, &k);
    f.small_fats = k / 4;
    f.small_fat = arena_alloc(&o->mem, k + 4);
    for (size_t i = 0; i < f.small_fats; i++) f.small_fat[i] = le32(links + 4 * i);
    f.small = chain(o, &f, le32(f.dir + 116), le32(f.dir + 120), false, &f.small_n);
    Places top = {0}, named = {0};
    Names names = {0};
    children(&f, 0, &top);
    const bool letter = child(&f, &top, "__properties_version1.0") != NONE;
    children(&f, child(&f, &top, "__nameid_version1.0"), &named);
    names.guids = stream(o, &f, child(&f, &named, "__substg1.0_00020102"), &names.guids_n);
    names.entries = stream(o, &f, child(&f, &named, "__substg1.0_00030102"), &names.entries_n);
    vec_free(&top), vec_free(&named);
    if (letter) item_read(o, &f, 0, &names, 32, it, 0);
    return letter;
}
