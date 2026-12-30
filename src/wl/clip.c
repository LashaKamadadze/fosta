#include "wl/plat.h"

Store own_clip, own_primary, own_drag;

// ── Contents ────────────────────────────────────────────────────
Blob *blob_new(const void *p, size_t n) {
    Blob *b = xmalloc(sizeof *b + n + 1);
    b->refs = 1;
    b->n = n;
    if (n) memcpy(b->data, p, n);
    b->data[n] = 0;
    return b;
}
Blob *blob_ref(Blob *b) { b->refs++; return b; }
void blob_unref(Blob *b) { if (b && --b->refs == 0) free(b); }

void clip_store_clear(Store *s) {
    for (int i = 0; i < s->items.n; i++) {
        free(s->items.v[i].mime);
        blob_unref(s->items.v[i].blob);
    }
    vec_free(&s->items);
    *s = (Store){0};
}
void clip_store_set(Store *s, const ClipItem *items, int n) {
    // Copied first: the items may point into the store itself
    Store fresh = {0};
    for (int i = 0; i < n; i++)
        vec_push(&fresh.items, ((Entry){xstrdup(items[i].mime), items[i].data ? blob_new(items[i].data, items[i].size) : NULL}));
    clip_store_clear(s);
    *s = fresh;
}
static void uris_to_gnome(const Blob *b, Buf *out) {
    buf_str(out, "copy");
    for (const char *s = b->data; *s;) {
        size_t n = strcspn(s, "\r\n");
        if (n && *s != '#') { buf_ch(out, '\n'); buf_add(out, s, n); }
        s += n + strspn(s + n, "\r\n");
    }
}
Blob *clip_store_get(Store *s, const char *mime) {
    if (!strcmp(mime, GNOME_FILES)) {
        Blob *uris = clip_store_get(s, "text/uri-list");
        if (!uris) return NULL;
        Buf b = {0};
        uris_to_gnome(uris, &b);
        blob_unref(uris);
        Blob *made = blob_new(b.p, b.n);
        buf_free(&b);
        return made;
    }
    for (int i = 0; i < s->items.n; i++) {
        Entry *e = &s->items.v[i];
        if (!str_ieq(e->mime, mime) && !(mime_is_text(e->mime) && mime_is_text(mime))) continue;
        if (!e->blob) {
            Buf b = {0};
            if (s->fn) s->fn(e->mime, &b, s->user);
            // The function may have changed the store; an entry that moved is not kept
            Blob *made = blob_new(b.p, b.n);
            buf_free(&b);
            if (i < s->items.n && !s->items.v[i].blob) s->items.v[i].blob = blob_ref(made);
            return made;
        }
        return blob_ref(e->blob);
    }
    return NULL;
}

// ── Types ───────────────────────────────────────────────────────
const char *const text_aliases[] = {"text/plain;charset=utf-8", "text/plain;charset=UTF-8", "UTF8_STRING", "text/plain", "TEXT", "STRING", NULL};

bool mime_is_text(const char *mime) {
    for (int i = 0; text_aliases[i]; i++) if (!strcmp(mime, text_aliases[i])) return true;
    return false;
}
const char *mime_public(const char *offered) {
    return mime_is_text(offered) ? "text/plain" : !strcmp(offered, GNOME_FILES) ? "text/uri-list" : offered;
}
const char *mime_match(const char *const *offered, int n, const char *want) {
    size_t len = strlen(want);
    if (mime_is_text(want)) {
        for (int a = 0; text_aliases[a]; a++)
            for (int i = 0; i < n; i++) if (!strcmp(offered[i], text_aliases[a])) return offered[i];
        return NULL;
    }
    for (int i = 0; i < n; i++) {
        if (len && want[len - 1] == '*' ? !strncasecmp(offered[i], want, len - 1) : str_ieq(offered[i], want)) return offered[i];
    }
    if (str_ieq(want, "text/uri-list")) for (int i = 0; i < n; i++) if (!strcmp(offered[i], GNOME_FILES)) return offered[i];
    return NULL;
}
static void gnome_to_uris(Buf *b) {
    Buf out = {0};
    buf_add(&out, "", 0);
    const char *s = b->p ? b->p : "";
    for (bool first = true; *s; first = false) {
        size_t n = strcspn(s, "\r\n");
        if (n && !first) { buf_add(&out, s, n); buf_str(&out, "\r\n"); }
        s += n + strspn(s + n, "\r\n");
    }
    buf_free(b);
    *b = out;
}
void clip_received(const char *mime, Buf *b) {
    if (!strcmp(mime, GNOME_FILES)) { gnome_to_uris(b); return; }
    if (strncasecmp(mime, "text/", 5) && !mime_is_text(mime)) return;
    const u8 *s = (const u8 *)b->p;
    if (b->n < 2 || !((s[0] == 0xFF && s[1] == 0xFE) || (s[0] == 0xFE && s[1] == 0xFF))) {
        if (b->n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) buf_drop(b, 3);
        return;
    }
    int hi = s[0] == 0xFE ? 0 : 1;
    Buf out = {0};
    for (size_t i = 2; i + 1 < b->n; i += 2) {
        u32 c = (u32)s[i + (size_t)hi] << 8 | s[i + 1 - (size_t)hi];
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < b->n) {
            u32 d = (u32)s[i + 2 + (size_t)hi] << 8 | s[i + 3 - (size_t)hi];
            if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
        }
        buf_utf8(&out, c);
    }
    buf_free(b);
    *b = out;
}
