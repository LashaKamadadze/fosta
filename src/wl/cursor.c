// Pointer pictures from the user's cursor theme (Xcursor files), for the
// compositors that do not draw them by name
#include "wl/wayland.h"
#include <limits.h>

static struct { ShmSurface s; int hot_x, hot_y, scale120; bool tried; } cache[CUR_HIDDEN];

static u32 le32(const Map *m, size_t at) {
    u32 v = 0;
    if (at + 4 <= m->n) memcpy(&v, m->p + at, 4);
    return v;
}
// The picture nearest to `size` pixels
static bool load(const char *path, int size, int c) {
    Map m = map_file(path);
    if (!m.p) return false;
    size_t best = 0;
    int best_off = INT_MAX;
    u32 count = le32(&m, 0) == 0x72756358 ? MIN(le32(&m, 12), 1024u) : 0; // "Xcur"
    for (u32 i = 0; i < count; i++) {
        size_t entry = (size_t)le32(&m, 4) + 12 * (size_t)i;
        if (le32(&m, entry) != 0xFFFD0002) continue;
        int off = abs((int)MIN(le32(&m, entry + 4), 4096u) - size);
        if (off < best_off) { best_off = off; best = le32(&m, entry + 8); }
    }
    u32 w = best ? le32(&m, best + 16) : 0, h = le32(&m, best + 20);
    bool ok = w && h && w <= 512 && h <= 512 && best + 36 + (size_t)w * h * 4 <= m.n;
    if (ok) {
        u32 *px = xmalloc((size_t)w * h * 4);
        memcpy(px, m.p + best + 36, (size_t)w * h * 4);
        cache[c].s = shm_surface(px, (int)w, (int)h, (int)w, cache[c].scale120);
        cache[c].hot_x = (int)MIN(le32(&m, best + 24), w) * 120 / cache[c].scale120;
        cache[c].hot_y = (int)MIN(le32(&m, best + 28), h) * 120 / cache[c].scale120;
        free(px);
        shm_surface_show(&cache[c].s);
    }
    unmap(m);
    return ok;
}
static bool in_theme(const char *theme, const char *name, int size, int c, int depth) {
    const char *home = getenv("HOME"), *path = getenv("XCURSOR_PATH"), *data = getenv("XDG_DATA_DIRS");
    Buf dirs = {0};
    if (path && *path) buf_str(&dirs, path);
    else buf_fmt(&dirs, "%s/.local/share/icons:%s/.icons:/usr/share/icons:/usr/share/pixmaps:/run/current-system/sw/share/icons", home ? home : "", home ? home : "");
    for (const char *d = data; d && *d;) {
        size_t n = strcspn(d, ":");
        buf_fmt(&dirs, ":%.*s/icons", (int)MIN(n, 1000u), d);
        d += n + (d[n] == ':');
    }
    bool ok = false;
    char *save = NULL, file[PATH_MAX], inherits[256] = "";
    for (char *d = strtok_r(dirs.p, ":", &save); d && !ok; d = strtok_r(NULL, ":", &save)) {
        if (!strncmp(d, "~/", 2)) snprintf(file, sizeof file, "%s/%s/%s/cursors/%s", home ? home : "", d + 2, theme, name);
        else snprintf(file, sizeof file, "%s/%s/cursors/%s", d, theme, name);
        ok = load(file, size, c);
        Buf index = {0};
        snprintf(file, sizeof file, "%s/%s/index.theme", d, theme);
        if (!ok && !*inherits && read_file(file, &index)) {
            const char *line = strstr(index.p, "\nInherits");
            const char *eq = line ? strchr(line, '=') : NULL;
            if (eq) sscanf(eq + 1, " %255[^\n,;]", inherits);
        }
        buf_free(&index);
    }
    buf_free(&dirs);
    if (!ok && depth < 4 && *inherits && !strchr(inherits, '/')) return in_theme(inherits, name, size, c, depth + 1);
    return ok;
}
bool theme_cursor(Cursor cur, int scale120, ShmSurface **surface, int *hot_x, int *hot_y) {
    // The names of CSS, then those of X
    static const char *const names[CUR_HIDDEN][3] = {
        [CUR_DEFAULT] = {"default", "left_ptr"}, [CUR_POINTER] = {"pointer", "hand2", "hand1"}, [CUR_TEXT] = {"text", "xterm"},
        [CUR_GRAB] = {"grab", "openhand", "fleur"}, [CUR_GRABBING] = {"grabbing", "closedhand", "fleur"},
        [CUR_COL_RESIZE] = {"col-resize", "sb_h_double_arrow"}, [CUR_ROW_RESIZE] = {"row-resize", "sb_v_double_arrow"},
        [CUR_NOT_ALLOWED] = {"not-allowed", "crossed_circle"}, [CUR_COPY] = {"copy", "left_ptr"}, [CUR_N] = {"n-resize", "top_side"},
        [CUR_S] = {"s-resize", "bottom_side"}, [CUR_E] = {"e-resize", "right_side"}, [CUR_W] = {"w-resize", "left_side"},
        [CUR_NE] = {"ne-resize", "top_right_corner"}, [CUR_NW] = {"nw-resize", "top_left_corner"},
        [CUR_SE] = {"se-resize", "bottom_right_corner"}, [CUR_SW] = {"sw-resize", "bottom_left_corner"},
    };
    int c = (unsigned)cur < CUR_HIDDEN ? (int)cur : CUR_DEFAULT;
    if (!wlg.viewporter.id) scale120 = 120; // without it the picture cannot be denser than the screen
    if (cache[c].tried && cache[c].scale120 != scale120) { shm_surface_free(&cache[c].s); cache[c].tried = false; }
    if (!cache[c].tried) {
        cache[c].tried = true;
        cache[c].scale120 = scale120;
        const char *theme = getenv("XCURSOR_THEME"), *size = getenv("XCURSOR_SIZE");
        int px = size ? atoi(size) : 24;
        px = (px >= 8 && px <= 128 ? px : 24) * scale120 / 120;
        const char *themes[] = {theme && *theme && !strchr(theme, '/') ? theme : "default", "default", "Adwaita", "breeze_cursors"};
        bool ok = false;
        for (int t = 0; t < COUNT(themes) && !ok; t++)
            for (int i = 0; i < 3 && !ok && names[c][i]; i++) ok = in_theme(themes[t], names[c][i], px, c, 0);
    }
    if (!cache[c].s.surface && c != CUR_DEFAULT) return theme_cursor(CUR_DEFAULT, scale120, surface, hot_x, hot_y);
    *surface = &cache[c].s;
    *hot_x = cache[c].hot_x;
    *hot_y = cache[c].hot_y;
    return cache[c].s.surface != 0;
}
void theme_forget(void) {
    for (int i = 0; i < CUR_HIDDEN; i++) shm_surface_free(&cache[i].s);
    memset(cache, 0, sizeof cache);
}
