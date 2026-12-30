// Which fonts there are. Reading them all takes long, so what was found is kept
// in an index file, good for as long as the font directories do not change.
#include "font/font_i.h"
#include "draw/image_font.h"
#include "sys/box.h"
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

enum { INDEX_VERSION = 0x466F0004 };
typedef struct { u32 path, pad; u64 ino; i64 mtime, ctime; } Stamp; // of a directory or a settings file
typedef struct { u32 version, stamps, faces, strings; u64 sum; } Head; // then stamps, faces, strings

static struct {
    const Stamp *stamps;
    const FaceInfo *faces;
    const char *str;
    int nstamps, n;
    u32 nstr;
} ix;
static bool in_box; // has nothing to tell anybody
static Face **open_faces;  // two for each: as it is, and cut for display sizes
static struct { const char *found; Face *upright[10], *slanted[10]; } fams[FAM_COUNT];

const char *info_str(u32 off) { return off < ix.nstr ? ix.str + off : ""; }

// ── Reading one file ────────────────────────────────────────────
static char *read_name(Tab name, int want) {
    int n = t16(name, 2);
    Tab store = toff16(name, 4);
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < n; i++) {
            u32 r = 6 + 12 * (u32)i;
            int plat = t16(name, r), lang = t16(name, r + 4);
            u32 len = t16(name, r + 8), off = t16(name, r + 10);
            if (t16(name, r + 6) != want || off + len > store.n || !len) continue;
            if (pass < 2 ? plat == 3 && (pass || lang == 0x409) : plat == 1) {
                Buf b = {0};
                if (plat == 1) buf_add(&b, store.p + off, len);
                else for (u32 k = 0; k + 1 < len; k += 2) { u32 u = t16(store, off + k); buf_utf8(&b, u && (u < 0xD800 || u > 0xDFFF) ? u : 0xFFFD); }
                return b.p;
            }
        }
    return NULL;
}
static void mark_pages(u8 *pages, u32 a, u32 b) {
    b = MIN(b, 0x1FFFFu);
    for (u32 p = a >> 8; a <= b && p <= b >> 8; p++) pages[p >> 3] |= (u8)(1 << (p & 7));
}
static void read_pages(const Face *f, u8 *pages) {
    Tab c = tsub(f->cmap, f->cmap_sub);
    if (f->cmap_format == 12 || f->cmap_format == 13) {
        u32 n = c.n > 16 ? MIN(t32(c, 12), (c.n - 16) / 12) : 0;
        for (u32 i = 0; i < n; i++) mark_pages(pages, t32(c, 16 + 12 * i), t32(c, 20 + 12 * i));
    } else if (f->cmap_format == 4) {
        u32 sx2 = t16(c, 6);
        for (u32 i = 0; i < sx2; i += 2) if (t16(c, 16 + sx2 + i) != 0xFFFF) mark_pages(pages, t16(c, 16 + sx2 + i), t16(c, 14 + i));
    } else memset(pages, 0xFF, 32);
}
typedef struct { FaceInfo info; char *family; } Found;
typedef struct { const char *path; Vec(Found) faces; } Job;
static void read_file_faces(Job *j) {
    Map m = map_file(j->path);
    if (m.n < 16) { unmap(m); return; }
    Tab f = {m.p, (u32)MIN(m.n, (size_t)UINT32_MAX)};
    bool ttc = !memcmp(m.p, "ttcf", 4);
    u32 n = ttc ? MIN(t32(f, 8), 256u) : 1;
    for (u32 i = 0; i < n; i++) {
        u32 off = ttc ? t32(f, 12 + 4 * i) : 0;
        Tab name = find_table(f, off, "name"), os2 = find_table(f, off, "OS/2"), fvar = find_table(f, off, "fvar");
        char *family = read_name(name, 16);
        if (!family) family = read_name(name, 1);
        Face *face = family ? face_from(m, i) : NULL;
        if (!face) { free(family); continue; }
        Found a = {.family = family, .info = {.index = i, .weight = os2.n ? t16(os2, 4) : 400, .width = os2.n ? (u8)CLAMP(t16(os2, 6), 1, 9) : 5,
                                              .italic = !!(t16(os2, 62) & 0x201), .color = face->cbdt.n > 0}};
        for (u32 k = 0, at = t16(fvar, 4); k < t16(fvar, 8) && at + 4 <= fvar.n; k++, at += t16(fvar, 10)) a.info.variable |= !memcmp(fvar.p + at, "wght", 4);
        read_pages(face, a.info.pages);
        vec_push(&j->faces, a);
        face->map = (Map){0}; // the other faces still need it
        face_free(face);
    }
    unmap(m);
}
static Vec(Job) jobs;
static _Atomic int next_job;
static void *scan_worker(void *arg) {
    for (int i; (i = next_job++) < jobs.n;) read_file_faces(&jobs.v[i]);
    return arg;
}

// ── Walking the directories ─────────────────────────────────────
static Vec(Stamp) new_stamps;
static Buf new_str;
static u32 keep_str(const char *s) {
    u32 at = (u32)new_str.n;
    buf_add(&new_str, s, strlen(s) + 1);
    return at;
}
static Stamp stamp_of(const char *path) {
    struct stat st;
    if (stat(path, &st)) return (Stamp){0};
    return (Stamp){.ino = st.st_ino, .mtime = st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec, .ctime = st.st_ctim.tv_sec * 1000000000 + st.st_ctim.tv_nsec};
}
static void keep_stamp(const char *path) {
    Stamp s = stamp_of(path);
    s.path = keep_str(path);
    vec_push(&new_stamps, s);
}
static void scan_dir(const char *dir, int depth) {
    for (int i = 0; i < new_stamps.n; i++) if (!strcmp(new_str.p + new_stamps.v[i].path, dir)) return;
    keep_stamp(dir);
    DIR *d = depth <= 8 ? opendir(dir) : NULL;
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && jobs.n < 20000) {
        char p[4096];
        if (e->d_name[0] == '.' || snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        struct stat st;
        if (e->d_type == DT_DIR || ((e->d_type == DT_LNK || e->d_type == DT_UNKNOWN) && !stat(p, &st) && S_ISDIR(st.st_mode))) scan_dir(p, depth + 1);
        else if (str_ends(p, ".ttf") || str_ends(p, ".otf") || str_ends(p, ".ttc") || str_ends(p, ".otc") || str_ends(p, ".TTF"))
            vec_push(&jobs, ((Job){.path = xstrdup(p)}));
    }
    closedir(d);
}
static void scan_top(const char *dir, void *user) { (void)user; scan_dir(dir, 0); }
static void conf_seen(const char *path, void *user) { (void)user; keep_stamp(path); }
static int by_path(const void *a, const void *b) { return strcmp(((const Job *)a)->path, ((const Job *)b)->path); }
static void build_index(Buf *out) {
    next_job = 0;
    keep_str("");
    font_dirs(scan_top, conf_seen, NULL); // the first stamp is that of the file where it begins
    if (!jobs.n) scan_dir("/usr/share/fonts", 0);
    if (!jobs.n) scan_dir("/run/current-system/sw/share/X11/fonts", 0);
    if (jobs.n) qsort(jobs.v, (size_t)jobs.n, sizeof *jobs.v, by_path);
    // Mostly waiting for the disk and for pages: several at once
    pthread_t t[7];
    int nt = 0;
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    while (nt < COUNT(t) && nt < cores - 1 && nt * 16 < jobs.n && !pthread_create(&t[nt], NULL, scan_worker, NULL)) nt++;
    scan_worker(NULL);
    while (nt) pthread_join(t[--nt], NULL);
    Vec(FaceInfo) faces = {0};
    for (int i = 0; i < jobs.n; i++) {
        Job *j = &jobs.v[i];
        u32 path = j->faces.n ? keep_str(j->path) : 0, fam = 0;
        for (int k = 0; k < j->faces.n; k++) {
            Found *a = &j->faces.v[k];
            if (!k || strcmp(a->family, j->faces.v[k - 1].family)) fam = keep_str(a->family);
            a->info.path = path;
            a->info.family = fam;
            vec_push(&faces, a->info);
        }
        for (int k = 0; k < j->faces.n; k++) free(j->faces.v[k].family);
        vec_free(&j->faces);
        free((char *)j->path);
    }
    vec_free(&jobs);
    Head h = {INDEX_VERSION, (u32)new_stamps.n, (u32)faces.n, (u32)new_str.n, 0};
    buf_add(out, &h, sizeof h);
    buf_add(out, new_stamps.v, (size_t)new_stamps.n * sizeof *new_stamps.v);
    if (faces.n) buf_add(out, faces.v, (size_t)faces.n * sizeof *faces.v);
    buf_add(out, new_str.p, new_str.n);
    ((Head *)(void *)out->p)->sum = hash_bytes(out->p + sizeof h, out->n - sizeof h, INDEX_VERSION);
    vec_free(&faces);
    vec_free(&new_stamps);
    buf_free(&new_str);
}
static bool use_index(const void *p, size_t n, bool check) {
    const Head *h = p;
    if (n < sizeof *h || h->version != INDEX_VERSION || h->stamps > 1 << 20 || h->faces > 1 << 20 || !h->strings) return false;
    size_t a = sizeof *h + h->stamps * sizeof(Stamp), b = a + h->faces * sizeof(FaceInfo);
    if (b + h->strings != n || h->sum != hash_bytes((const char *)p + sizeof *h, n - sizeof *h, INDEX_VERSION) || ((const char *)p)[n - 1]) return false;
    ix.stamps = (const Stamp *)(const void *)(h + 1);
    ix.faces = (const FaceInfo *)(const void *)((const char *)p + a);
    ix.str = (const char *)p + b;
    ix.nstamps = (int)h->stamps; ix.n = (int)h->faces; ix.nstr = h->strings;
    char conf[4096];
    font_conf(conf, sizeof conf);
    if (check && (!ix.nstamps || strcmp(info_str(ix.stamps[0].path), conf))) return false; // made with other settings
    for (int i = 0; check && i < ix.nstamps; i++) {
        Stamp s = stamp_of(info_str(ix.stamps[i].path)), o = ix.stamps[i];
        if (s.ino != o.ino || s.mtime != o.mtime || s.ctime != o.ctime) return false;
    }
    return true;
}
static void save_index(const char *path, const Buf *b) { // no fsync: a broken file is noticed and made anew
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return;
    bool ok = write(fd, b->p, b->n) == (ssize_t)b->n;
    ok = !close(fd) && ok;
    if (!ok || rename(tmp, path)) unlink(tmp);
}
static void load_index(void) {
    char path[1100] = "";
    struct stat st;
    const char *dir = dir_cache();
    bool own = !stat(dir, &st) && S_ISDIR(st.st_mode) && st.st_uid == getuid() && !(st.st_mode & 022);
    if (own) {
        snprintf(path, sizeof path, "%s/fonts", dir);
        Map m = map_file(path);
        if (use_index(m.p, m.n, true)) return;
        unmap(m);
    }
    Buf b = {0};
    build_index(&b);
    static Vec(char *) kept; // the faces are read from it for as long as we run
    vec_push(&kept, b.p);
    if (own) save_index(path, &b);
    if (!use_index(b.p, b.n, false)) die("cannot read the fonts");
}

// ── Choosing faces ──────────────────────────────────────────────
// In the box (docs/sandbox.md) no file can be opened later, and any character may ask for any font: there all of them are mapped at
// the start, which reads nothing of them, and stay so. By the place of the path in the index
typedef struct { u32 path; Map map; } Mapped;
static Vec(Mapped) mapped;
static bool all_mapped;
static int by_place(const void *a, const void *b) { u32 x = ((const Mapped *)a)->path, y = ((const Mapped *)b)->path; return x < y ? -1 : x > y; }
void font_box_init(void) {
    in_box = true;
    font_init();
    for (int i = 0; i < ix.n; i++) if (!i || ix.faces[i].path != ix.faces[i - 1].path) vec_push(&mapped, ((Mapped){ix.faces[i].path, map_file(info_str(ix.faces[i].path))}));
    if (mapped.n) qsort(mapped.v, (size_t)mapped.n, sizeof *mapped.v, by_place);
    all_mapped = true;
}
static Face *face_open(const FaceInfo *info, float opsz) {
    const Mapped *have = all_mapped && mapped.n ? bsearch(&(Mapped){.path = info->path}, mapped.v, (size_t)mapped.n, sizeof *mapped.v, by_place) : NULL;
    Map m = have ? have->map : all_mapped ? (Map){0} : map_file(info_str(info->path));
    Face *f = m.p ? face_from(m, info->index) : NULL;
    if (!f) { if (!all_mapped) unmap(m); return NULL; }
    if (all_mapped) f->map = (Map){0}; // others need it, whatever happens to this face
    f->info = info;
    f->opsz = opsz;
    return f;
}
static Face *info_face(int i, bool display) {
    static bool tried[2][1 << 16];
    int k = i * 2 + display;
    if (i < 1 << 16 && !open_faces[k] && !tried[display][i]) {
        tried[display][i] = true;
        open_faces[k] = face_open(&ix.faces[i], display ? 28 : 0);
    }
    return open_faces[k];
}
static int face_cost(const FaceInfo *f, int weight, bool italic) {
    return (f->variable ? 0 : abs(f->weight - weight)) + (f->italic != italic ? 1000 : 0) + abs(f->width - 5) * 300;
}
static int find_family(const char *family, int weight, bool italic) {
    int best = -1, cost = 1 << 30;
    u32 last = 0;
    bool same = false;
    for (int i = 0; i < ix.n; i++) {
        const FaceInfo *f = &ix.faces[i];
        if (f->family != last) last = f->family, same = str_ieq(info_str(last), family);
        if (!same) continue;
        int c = face_cost(f, weight, italic);
        if (c < cost) cost = c, best = i;
    }
    return best;
}
Face *style_face(TextStyle st) {
    int fam = st.family < FAM_COUNT ? st.family : FAM_UI, w = st.weight ? CLAMP((st.weight + 50) / 100, 1, 9) : 4;
    Face **slot = st.italic ? &fams[fam].slanted[w] : &fams[fam].upright[w];
    if (*slot) return *slot;
    int i = find_family(fams[fam].found, w * 100, st.italic);
    if (i >= 0) *slot = info_face(i, fam == FAM_DISPLAY);
    for (i = 0; i < ix.n && !*slot; i++) *slot = info_face(i, false); // the file broke: anything is better than nothing
    return *slot;
}
Face *emoji_face(void) {
    static Face *f;
    static bool looked;
    if (looked) return f;
    looked = true;
    int best = find_family("Noto Color Emoji", 400, false);
    if (best >= 0 && !ix.faces[best].color) best = -1;
    for (int i = 0; i < ix.n && best < 0; i++) if (ix.faces[i].color) best = i;
    return f = best >= 0 ? info_face(best, false) : NULL;
}
// How badly a family suits as a stand-in; the plain, general ones come first
static int family_cost(const char *name, bool serif, int han) {
    static const char *odd[] = {" UI", "Mono", "Display", "Looped", "Unjoined", "Nastaliq", "Kufi", "Rashi", "Vertical", "Rotated", "Duployan", "Nerd", "Semi", "Condensed", "Math", "Symbols", "Music"};
    static const char *kind[] = {"Noto Sans CJK", "Source Han Sans", "Noto Serif CJK", "Source Han Serif"};
    int c = (int)strlen(name);
    if (serif && str_starts(name, "Noto Serif")) c += 0;
    else if (str_starts(name, "Noto Sans")) c += 100;
    else if (str_starts(name, "Noto ")) c += 300;
    else if (str_starts(name, "DejaVu Sans")) c += 400;
    else if (str_starts(name, "Source Han Sans")) c += 100;
    else c += 600;
    for (int i = 0; i < COUNT(odd); i++) if (strstr(name, odd[i])) c += 200;
    for (int i = 0; i < COUNT(kind); i++) if (str_starts(name, kind[i])) {
        const char *want = han == SC_HIRAGANA ? " JP" : han == SC_HANGUL ? " KR" : han == SC_BOPOMOFO ? " TC" : " SC";
        if (!str_ends(name, want)) c += 50;
    }
    return c;
}
Face *fallback_face(u32 cp, TextStyle st, int han) {
    static struct { u32 cp, style; Face *f; } cache[1024];
    if (cp >= 0x20000 && (cp >> 16) > 3) return NULL;
    bool serif = st.family == FAM_SERIF;
    int weight = st.weight ? st.weight : 400;
    u32 style = 1u + (u32)(weight + 50) / 100 + (serif ? 16u : 0) + (st.italic ? 32u : 0) + ((u32)han << 8), h = (cp * 31 + style * 7) & 1023;
    if (cache[h].cp == cp && cache[h].style == style) return cache[h].f;
    cache[h].cp = cp; cache[h].style = style; cache[h].f = NULL;
    if (uni(cp)->flags & UF_CN) return NULL;
    u32 page = cp >> 8;
    int last_cost = -1, last_i = -1;
    for (int tries = 0; tries < 200; tries++) { // the best that is not worse than the one before
        int best = -1, cost = 1 << 30, fam_cost = 0;
        u32 fam = ~0u;
        for (int i = 0; i < ix.n; i++) {
            const FaceInfo *f = &ix.faces[i];
            if (f->color || (page < 0x200 && !(f->pages[page >> 3] >> (page & 7) & 1))) continue;
            if (f->family != fam) fam = f->family, fam_cost = family_cost(info_str(fam), serif, han) * 4000;
            int c = fam_cost + face_cost(f, weight, st.italic);
            if (c < last_cost || (c == last_cost && i <= last_i) || c >= cost) continue;
            cost = c; best = i;
        }
        if (best < 0) return NULL;
        last_cost = cost; last_i = best;
        if (open_faces[best * 2]) { if (face_glyph(open_faces[best * 2], cp)) return cache[h].f = open_faces[best * 2]; continue; }
        Face *f = face_open(&ix.faces[best], 0);
        if (f && face_glyph(f, cp)) return cache[h].f = open_faces[best * 2] = f;
        face_free(f);
    }
    return NULL;
}

int find_font(const char *family) { return find_family(family, 400, false); }
const char *find_path(int font) { return info_str(ix.faces[font].path); }
int find_reload(void) { load_index(); return ix.n; }
const char *font_describe(int family) { return family >= 0 && family < FAM_COUNT && fams[family].found ? fams[family].found : ""; }
void font_init(void) {
    if (ix.n) return;
    double t = now_s();
    load_index();
    if (!ix.n) die("no fonts found: install Inter, Noto Sans or DejaVu Sans");
    open_faces = xcalloc((size_t)ix.n * 2, sizeof *open_faces);
    static const char *want[FAM_COUNT][8] = {
        [FAM_UI] = {"Inter", "Inter Variable", "Adwaita Sans", "Cantarell", "Noto Sans", "DejaVu Sans", "Liberation Sans"},
        [FAM_DISPLAY] = {"Inter Display", "Inter Variable", "Inter", "Adwaita Sans", "Cantarell", "Noto Sans", "DejaVu Sans"},
        [FAM_MONO] = {"JetBrains Mono", "JetBrainsMono Nerd Font", "Adwaita Mono", "Noto Sans Mono", "DejaVu Sans Mono", "Liberation Mono"},
        [FAM_SERIF] = {"Source Serif 4", "Noto Serif", "TeX Gyre Pagella", "Liberation Serif", "DejaVu Serif"},
    };
    for (int f = 0; f < FAM_COUNT; f++) {
        for (int i = 0; i < 8 && !fams[f].found; i++) if (want[f][i] && find_family(want[f][i], 400, false) >= 0) fams[f].found = want[f][i];
        if (!fams[f].found) fams[f].found = info_str(ix.faces[0].family);
    }
    if (!in_box) log_msg("%d font faces in %.1f ms; interface in %s", ix.n, (now_s() - t) * 1e3, fams[FAM_UI].found);
}
