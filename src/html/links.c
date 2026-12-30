// Addresses: found in text, checked for tricks, cleaned of what follows the reader around.
#include "html/style.h"

static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool alnum(char c) { return digit(c) || (low(c) >= 'a' && low(c) <= 'z'); }
static bool has_prefix(const char *s, const char *end, const char *p) {
    for (; *p; s++, p++) if (s >= end || low(*s) != *p) return false;
    return true;
}

// ── Finding addresses in text ───────────────────────────────────
static bool known_tld(const char *s, size_t n) { // enough for addresses written without "www."
    static const char *list = " com org net edu gov io ge ru ua de uk fr eu info dev app ai me tv co am az tr it es nl pl ch at be se no fi "
                              "cz jp cn in br us ca au biz online shop site tech cloud page ";
    char t[16] = " ";
    if (n < 2 || n > 10) return false;
    for (size_t i = 0; i < n; i++) t[i + 1] = low(s[i]);
    t[n + 1] = ' ', t[n + 2] = 0;
    return strstr(list, t) != NULL;
}
static const char *address_end(const char *s, const char *end) { // where an address stops, without the sentence around it
    const char *e = s;
    int round = 0, square = 0;
    while (e < end) {
        u8 c = (u8)*e;
        if (c <= ' ' || c == '<' || c == '>' || c == '"' || c == '`' || c == '|' || c == '\\' || c == '{' || c == '}' || c == '^' || c == 0x7F) break;
        if (c == 0xC2 && e + 1 < end && ((u8)e[1] == 0xA0 || (u8)e[1] == 0xAB || (u8)e[1] == 0xBB)) break;
        if (c == 0xE2 && e + 2 < end && (u8)e[1] == 0x80) break; // typographic quotes, dashes, ellipsis, odd spaces
        if (c == 0xE3 && e + 2 < end && (u8)e[1] == 0x80) break; // 。 and 、
        if (c == '(') round++;
        if (c == '[') square++;
        if (c == ')' && --round < 0) break;
        if (c == ']' && --square < 0) break;
        e++;
    }
    while (e > s && strchr(".,;:!?'*_~", e[-1])) e--;
    return e;
}
static size_t host_length(const char *s, const char *end) {
    const char *p = s;
    while (p < end && (alnum(*p) || *p == '-' || *p == '.' || (u8)*p >= 0x80)) p++;
    while (p > s && (p[-1] == '.' || p[-1] == '-')) p--;
    return (size_t)(p - s);
}
bool find_link(const char *s, size_t n, size_t from, size_t *start, size_t *end, bool *mail) {
    const char *lim = s + n;
    for (size_t i = from; i < n; i++) {
        const char *p = s + i;
        char c = *p;
        *mail = false;
        if (c == ':' && has_prefix(p, lim, "://")) {
            const char *b = p;
            while (b > s + from && p - b < 8 && alnum(b[-1])) b--;
            if (has_prefix(b, p, "http") && ((p - b == 4) || (p - b == 5 && low(b[4]) == 's'))) {}
            else if (p - b != 3 || !has_prefix(b, p, "ftp")) continue;
            const char *e = address_end(p + 3, lim);
            if (e - p < 5 || !host_length(p + 3, e)) continue;
            *start = (size_t)(b - s); *end = (size_t)(e - s);
            return true;
        }
        if (c == '@' && i > from) {
            const char *b = p;
            while (b > s + from && p - b < 64 && (alnum(b[-1]) || strchr("._%+-'=", b[-1]) || (u8)b[-1] >= 0x80)) b--;
            while (b < p && ((u8)*b & 0xC0) == 0x80) b++; // not from the middle of a character on
            while (b < p && strchr(".'-=", *b)) b++;
            size_t h = host_length(p + 1, lim);
            const char *dot = h ? memrchr(p + 1, '.', h) : NULL;
            if (b == p || !dot || p + 1 + h - dot < 3 || digit(dot[1])) continue;
            const char *e = p + 1 + h;
            while (e > dot + 1 && (u8)e[-1] >= 0x80 && !((u8)dot[1] >= 0x80)) e--; // glued to a following word
            if (e - b > 200) continue;
            *start = (size_t)(b - s); *end = (size_t)(e - s);
            *mail = true;
            return true;
        }
        bool edge = i == 0 || (!alnum(p[-1]) && !strchr("@/.-_=", p[-1]) && (u8)p[-1] < 0x80) || (i >= 2 && (u8)p[-1] >= 0x80 && (u8)p[-2] == 0xC2);
        if (!edge || !alnum(c)) continue;
        if ((c == 'm' || c == 'M') && has_prefix(p, lim, "mailto:")) {
            const char *e = address_end(p + 7, lim);
            if (e - p > 9 && memchr(p, '@', (size_t)(e - p))) { *start = i; *end = (size_t)(e - s); return true; }
        }
        size_t h = host_length(p, lim);
        if (h < 4 || h > 253 || (p + h < lim && p[h] == '@')) { continue; }
        const char *dot = memrchr(p, '.', h);
        if (!dot || dot == p) continue;
        bool www = has_prefix(p, lim, "www.") && h > 6;
        if (!www && (!known_tld(dot + 1, (size_t)(p + h - dot - 1)) || dot - p < 2 || digit(dot[1]) || (p + h < lim && (p[h] == '(' || p[h] == '_' || p[h] == '='))))
            continue;
        if (has_prefix(p + h, lim, "://")) continue;
        const char *e = p + h;
        if (e < lim && (*e == '/' || *e == '?' || *e == '#' || (*e == ':' && e + 1 < lim && digit(e[1])))) e = address_end(p, lim);
        *start = i; *end = (size_t)(e - s);
        return true;
    }
    return false;
}

void autolink(Tree *t) {
    for (Node *n = t->body; n;) {
        if (n->tag == T_a || n->tag == T_button || n->tag == T_textarea || n->tag == T_select) { n = node_skip(n, t->body); continue; }
        Node *next = node_next(n, t->body);
        if (n->tag != T_TEXT || n->n < 6 || n->ws || t->nodes > MAX_NODES - 10) { n = next; continue; }
        const char *s = n->text;
        size_t len = (size_t)n->n, at = 0, a, b;
        bool mail;
        if (!memchr(s, '.', len)) { n = next; continue; }
        while (t->nodes < MAX_NODES - 10 && find_link(s, len, at, &a, &b, &mail)) {
            if (a > at) {
                Node *before = node_new(t, T_TEXT);
                before->text = arena_strndup(t->mem, s + at, a - at);
                before->n = (int)(a - at);
                before->order = n->order;
                node_before(n, before);
            }
            Node *link = node_new(t, T_a), *in = node_new(t, T_TEXT);
            const char *word = arena_strndup(t->mem, s + a, b - a);
            bool bare = !mail && !strstr(word, "://") && !str_istarts(word, "mailto:");
            attr_set(t->mem, link, A_href, mail ? arena_printf(t->mem, "mailto:%s", word) : bare ? arena_printf(t->mem, "https://%s", word) : word);
            link->order = in->order = n->order;
            in->text = word;
            in->n = (int)(b - a);
            node_before(n, link);
            node_append(link, in);
            at = b;
        }
        if (at) { // what is left stays in the old node
            n->text = arena_strndup(t->mem, s + at, len - at);
            n->n = (int)(len - at);
            n->ws = false;
        }
        n = next;
    }
}

// ── What an address is ──────────────────────────────────────────
static size_t scheme_length(const char *s) { // browsers skip tabs and line feeds inside, so does this
    size_t i = 0;
    while (alnum(s[i]) || s[i] == '+' || s[i] == '-' || s[i] == '.' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r') i++;
    return s[i] == ':' ? i : 0;
}
bool image_quotable(const char *url) {
    while (*url && (u8)*url <= ' ') url++;
    return str_istarts(url, "http://") || str_istarts(url, "https://") || str_istarts(url, "cid:") || str_starts(url, "//") || (str_istarts(url, "data:image/") && !str_istarts(url, "data:image/svg")); // an SVG is a program of its own
}
bool link_ok(const char *href) {
    static const char *good[] = {"http", "https", "mailto", "tel", "sms", "ftp", "xmpp", "geo", "webcal", "callto"};
    while (*href && (u8)*href <= ' ') href++;
    if (str_starts(href, "//") || str_istarts(href, "www.")) return true;
    char t[16];
    size_t n = scheme_length(href), k = 0;
    for (size_t i = 0; i < n && k < sizeof t - 1; i++) if (!space(href[i])) t[k++] = low(href[i]);
    t[k] = 0;
    for (int i = 0; i < COUNT(good); i++) if (!strcmp(t, good[i])) return href[n + 1] != 0;
    return false;
}
static bool host_in(const char *url, char *out, size_t size) {
    if (str_istarts(url, "mailto:")) {
        const char *at = strchr(url, '@');
        if (!at) return false;
        url = at + 1;
    } else if (str_istarts(url, "http:") || str_istarts(url, "https:") || str_istarts(url, "ftp:")) { // "https:/x.y", "https:\\x.y": all the same to a browser
        url += scheme_length(url) + 1;
        while (*url == '/' || *url == '\\') url++;
    } else if (scheme_length(url) && str_starts(url + scheme_length(url) + 1, "//")) url += scheme_length(url) + 3;
    else if (str_starts(url, "//")) url += 2;
    else if (scheme_length(url) && !digit(url[scheme_length(url) + 1])) return false;
    size_t n = strcspn(url, "/\\?#");
    const char *at = memrchr(url, '@', n); // "https://bank.com@elsewhere.net"
    if (at) n -= (size_t)(at + 1 - url), url = at + 1;
    const char *port = memrchr(url, ':', n);
    if (port && port > url && !memchr(url, ']', n)) n = (size_t)(port - url);
    while (n && url[n - 1] == '.') n--;
    if (!n || n >= size) return false;
    const char *s = url, *end = url + n;
    char *o = out;
    while (s < end) {
        char t[4];
        int k = utf8_put(t, cp_lower(utf8_next(&s, end)));
        if (o + k >= out + size) return false;
        memcpy(o, t, (size_t)k);
        o += k;
    }
    *o = 0;
    return strchr(out, '.') || strchr(out, ':') || !strcmp(out, "localhost");
}
bool url_host(const char *url, char *out, size_t size) { // browsers do not see tabs and line ends, wherever they stand
    while (*url && (u8)*url <= ' ') url++;
    char *seen = xmalloc(strlen(url) + 1), *w = seen;
    for (; *url; url++) if (*url != '\t' && *url != '\n' && *url != '\r') *w++ = *url;
    *w = 0;
    bool ok = host_in(seen, out, size);
    free(seen);
    return ok;
}

// RFC 3492, one way only: so that "bücher.de" and "xn--bcher-kva.de" are the same
static void ascii_host(const char *host, char *out, size_t size) {
    size_t o = 0;
    while (*host) {
        size_t n = strcspn(host, ".");
        u32 cp[64];
        int len = 0, basic = 0;
        bool plain = true;
        for (const char *s = host, *e = host + n; s < e && len < 64;) { cp[len] = utf8_next(&s, e); plain = plain && cp[len] < 0x80; len++; }
        char t[256];
        int k = 0;
        if (plain) { k = (int)MIN(n, sizeof t); memcpy(t, host, (size_t)k); }
        else {
            memcpy(t, "xn--", 4);
            k = 4;
            for (int i = 0; i < len; i++) if (cp[i] < 0x80) t[k++] = (char)cp[i], basic++;
            if (basic) t[k++] = '-';
            u32 lo = 128, delta = 0, bias = 72;
            for (int done = basic; done < len;) {
                u32 m = 0x10FFFF;
                for (int i = 0; i < len; i++) if (cp[i] >= lo && cp[i] < m) m = cp[i];
                delta += (m - lo) * (u32)(done + 1);
                lo = m;
                for (int i = 0; i < len; i++) {
                    if (cp[i] < lo) delta++;
                    if (cp[i] != lo) continue;
                    u32 q = delta;
                    for (u32 b = 36; k < 240; b += 36) {
                        u32 th = b <= bias ? 1 : b >= bias + 26 ? 26 : b - bias;
                        if (q < th) break;
                        u32 d = th + (q - th) % (36 - th);
                        t[k++] = (char)(d < 26 ? 'a' + d : '0' + d - 26);
                        q = (q - th) / (36 - th);
                    }
                    if (k < 240) t[k++] = (char)(q < 26 ? 'a' + q : '0' + q - 26);
                    delta = done == basic ? delta / 700 : delta / 2;
                    delta += delta / (u32)(done + 1);
                    u32 z = 0;
                    while (delta > 455) delta /= 35, z += 36;
                    bias = z + 36 * delta / (delta + 38);
                    delta = 0;
                    done++;
                }
                delta++;
                lo++;
            }
        }
        for (int i = 0; i < k && o + 2 < size; i++) out[o++] = t[i];
        host += n;
        if (*host == '.') { if (o + 2 < size) out[o++] = '.'; host++; }
    }
    out[o] = 0;
}
static const char *registered(const char *host) { // the part somebody owns: "mail.example.co.uk" → "example.co.uk"
    static const char *second = " co com org net gov edu ac or ne go gob nom mil ";
    if (digit(host[strlen(host) - 1])) return host; // a number
    const char *p[3] = {host, host, host};
    int dots = 0;
    for (const char *s = host + strlen(host); s > host; s--) if (s[-1] == '.') { if (dots == 3) break; p[dots++] = s; }
    if (dots < 2) return host;
    char t[16];
    size_t n = (size_t)(p[0] - 1 - p[1]);
    if (n <= 4 && strlen(p[0]) == 2) {
        snprintf(t, sizeof t, " %.*s ", (int)n, p[1]);
        if (strstr(second, t)) return dots == 2 ? host : p[2];
    }
    return p[1];
}
static bool same_site(const char *a, const char *b) {
    char x[400], y[400];
    ascii_host(a, x, sizeof x);
    ascii_host(b, y, sizeof y);
    return *x && *y && !strcmp(registered(x), registered(y));
}
// As the eye reads it: dots of other alphabets are dots, and what has no width is not there
static void visible(const char *s, Buf *out) {
    buf_add(out, "", 0);
    for (const char *end = s + strlen(s); s < end;) {
        u32 c = utf8_next(&s, end);
        if (c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x2069) || c == 0xFEFF) continue;
        buf_utf8(out, c == 0x3002 || c == 0xFF0E || c == 0xFF61 || c == 0x2024 ? '.' : c >= 0xFF01 && c <= 0xFF5E ? c - 0xFEE0 : c);
    }
}
static bool lies(const char *text, const char *href) {
    size_t n = strlen(text), a, b;
    bool mail;
    char shown[300], real[300];
    if (!find_link(text, n, 0, &a, &b, &mail)) return false;
    // Only when the address is what one sees, not a name somewhere in a sentence
    size_t rest = 0;
    for (size_t i = 0; i < n; i++) if ((i < a || i >= b) && !space(text[i])) rest++;
    if (rest > 24) return false;
    char *word = xstrndup(text + a, b - a);
    const char *at = mail ? strchr(word, '@') : NULL;
    bool ok = url_host(at ? at + 1 : word, shown, sizeof shown), web = str_istarts(href, "http");
    free(word);
    if (!ok) return false;
    if (!url_host(href, real, sizeof real)) return web; // it says where it leads, and we cannot tell where that is
    if (same_site(shown, real)) return false;
    Buf clean = {0};
    bool changed = link_clean(href, &clean); // a wrapped address may lead where it says after all
    bool honest = changed && url_host(clean.p, real, sizeof real) && same_site(shown, real);
    buf_free(&clean);
    return !honest;
}
bool link_deceptive(const char *text, const char *href) {
    if (strlen(text) > 2000) return false;
    Buf t = {0};
    visible(text, &t);
    while (*href && (u8)*href <= ' ') href++;
    bool r = lies(t.p, href);
    buf_free(&t);
    return r;
}

// ── Pictures that report back ───────────────────────────────────
static float tiny(const Node *n, AttrId id, const char *prop) { // the size it asks for, or -1
    const char *v = attr_get(n, id), *st = attr_get(n, A_style);
    float r = -1;
    if (v && (digit(*v) || *v == '.') && !strchr(v, '%')) r = strtof(v, NULL);
    if (!st) return r;
    const char *end = st + strlen(st), *name, *val;
    size_t nn, vn;
    bool imp;
    while (decl_next(&st, end, &name, &nn, &val, &vn, &imp))
        if (nn == strlen(prop) && has_prefix(name, name + nn, prop) && vn && (digit(*val) || *val == '.') && val[vn - 1] != '%') r = strtof(val, NULL);
    return r;
}
bool image_is_tracker(const Node *n, const char *url) {
    static const char *marks[] = {"/wf/open", "/track/open", "/trk/open", "/open.php", "/open.aspx", "/e/open", "/e/o/", "/o.gif", "open?upn=", "mailtrack.io/", "/pixel.gif",
        "/pixel.png", "/pixel?", "/beacon", "t.yesware.com", "mailfoogae.appspot.com", "getnotify.com", "bananatag.com", "emltrk.com", "doubleclick.net/",
        "facebook.com/tr", "google-analytics.com/", "awstrack.me/I0/", "pstmrk.it/open", "r.superhuman.com", "sidekickopen", "list-manage.com/track/",
        "linkedin.com/emimp/", "api.mixpanel.com/track", "mandrillapp.com/track/", "/emimp/", "/notifications/beacon", "email-open", "/imp?", "/1x1.",
        "app.link/3p?", "/open/log/", "streak.com/", "mixmax.com/api/track", "/tracking/open", "/trackopen", "mjt.lu/oo/", "klclick.com/open", "exct.net/open"};
    if (!url || !(str_istarts(url, "http:") || str_istarts(url, "https:") || str_starts(url, "//"))) return false;
    float w = tiny(n, A_width, "width"), h = tiny(n, A_height, "height");
    if (w >= 0 && h >= 0 && w <= 2 && h <= 2) return true;
    const char *end = url + strlen(url);
    for (int i = 0; i < COUNT(marks); i++) if (find_ci(url, end, marks[i])) return w <= 3 || h <= 3; // a real picture says its size
    return false;
}
bool image_declares_hidden(const Node *n) {
    const char *st = attr_get(n, A_style), *url = attr_get(n, A_src);
    return st && url && (str_istarts(url, "http:") || str_istarts(url, "https:") || str_starts(url, "//")) && css_declares_hidden(st);
}

// ── Cleaning ────────────────────────────────────────────────────
static bool tracking_param(const char *s, size_t n) {
    static const char *names[] = {"fbclid", "gclid", "gclsrc", "dclid", "gbraid", "wbraid", "msclkid", "twclid", "ttclid", "yclid", "ysclid", "igshid", "igsh",
        "mc_eid", "mc_cid", "_hsenc", "_hsmi", "__hssc", "__hstc", "__hsfp", "hsctatracking", "vero_id", "vero_conv", "mkt_tok", "oly_enc_id", "oly_anon_id",
        "_openstat", "wickedid", "s_cid", "rb_clickid", "ml_subscriber", "ml_subscriber_hash", "_ga", "_gl", "trk_contact", "trk_msg", "trk_module", "trk_sid",
        "sc_cid", "elqtrackid", "elqtrack", "elq", "elqaid", "elqat", "elqcampaignid", "elqak", "ck_subscriber_id", "dm_i", "ref_src", "ref_url", "_branch_match_id",
        "_branch_referrer", "_bta_tid", "_bta_c", "guce_referrer", "guce_referrer_sig", "guccounter", "mibextid", "ncid", "zanpid", "epik", "srsltid", "_kx", "__s",
        "nr_email_referer", "cvid", "oicd", "trkemail", "trackingid", "midtoken", "midsig", "lipi", "otptoken", "et_rid", "sfmc_id", "sfmc_activityid", "spmailingid",
        "spuserid", "spjobid", "spreportid", "inf_contact_key", "gaa_at", "ao_noptimize", "mkcid", "mkrid", "campid"};
    static const char *starts[] = {"utm_", "pk_", "mtm_", "piwik_", "matomo_", "hsa_", "bsft_", "at_custom", "ga_", "itm_"};
    char t[40];
    if (!n || n >= sizeof t) return false;
    for (size_t i = 0; i < n; i++) t[i] = low(s[i]);
    t[n] = 0;
    for (int i = 0; i < COUNT(starts); i++) if (str_starts(t, starts[i])) return true;
    for (int i = 0; i < COUNT(names); i++) if (!strcmp(t, names[i])) return true;
    return false;
}
static void percent(const char *s, size_t n, bool plus, Buf *out) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n && hex_value(s[i + 1]) >= 0 && hex_value(s[i + 2]) >= 0) {
            char c = (char)(hex_value(s[i + 1]) << 4 | hex_value(s[i + 2]));
            if ((u8)c > ' ' && c != 0x7F) buf_ch(out, c); else buf_add(out, s + i, 3); // white space stays written out
            i += 2;
        } else buf_ch(out, plus && s[i] == '+' ? ' ' : s[i]);
    }
}
static bool parameter(const char *url, const char *name, Buf *out) {
    const char *q = strchr(url, '?');
    size_t nn = strlen(name);
    while (q && *q && *q != '#') {
        q++;
        size_t n = strcspn(q, "&#");
        if (n > nn && q[nn] == '=' && !strncmp(q, name, nn)) { percent(q + nn + 1, n - nn - 1, false, out); return out->n > 0; }
        q += n;
    }
    return false;
}
static bool below(const char *host, const char *site) { // the site itself or a part of it, not "evilsite.com"
    size_t n = strlen(host), k = strlen(site);
    return n >= k && !strcmp(host + n - k, site) && (n == k || host[n - k - 1] == '.');
}
static bool of_google(const char *host) { // google.com, www.google.ge, google.co.uk; not google.evil.com
    const char *g = strstr(host, "google."), *t = g ? g + 7 : "";
    if (!g || (g != host && g[-1] != '.')) return false;
    if (!strncmp(t, "com.", 4) || !strncmp(t, "co.", 3)) t = strchr(t, '.') + 1;
    return !strcmp(t, "com") || (strlen(t) == 2 && !strchr(t, '.'));
}
static bool unwrap(const char *url, Buf *out) { // redirectors that carry the target with them
    static const struct { const char *host, *path, *param; } list[] = {
        {"google.*", "/url", "q"}, {"google.*", "/url", "url"}, {"l.facebook.com", "/l.php", "u"}, {"lm.facebook.com", "/l.php", "u"},
        {"l.instagram.com", "/", "u"}, {"out.reddit.com", "/", "url"}, {"safelinks.protection.outlook.com", "/", "url"},
        {"youtube.com", "/redirect", "q"}, {"linkedin.com", "/redir/redirect", "url"}, {"linkedin.com", "/safety/go", "url"}, {"slack-redir.net", "/link", "url"},
        {"vk.com", "/away.php", "to"}, {"t.umblr.com", "/redirect", "z"}, {"duckduckgo.com", "/l/", "uddg"}, {"steamcommunity.com", "/linkfilter/", "url"},
        {"steamcommunity.com", "/linkfilter/", "u"}, {"medium.com", "/r/", "url"}, {"curseforge.com", "/linkout", "remoteUrl"}, {"bing.com", "/redirect", "url"},
        {"clickserve.dartsearch.net", "/link/click", "ds_dest_url"}, {"googleadservices.com", "/pagead/aclk", "adurl"}, {"go.redirectingat.com", "/", "url"},
        {"mail.ru", "/proxy", "url"}, {"anonym.to", "/", "url"}, {"exit.sc", "/", "url"}};
    char host[300];
    if (!url_host(url, host, sizeof host)) return false;
    const char *path = strstr(url, "//");
    path = path ? path + 2 + strcspn(path + 2, "/?#") : "";
    for (int i = 0; i < COUNT(list); i++) {
        const char *h = list[i].host;
        bool hit = str_ends(h, "*") ? of_google(host) : below(host, h);
        if (!hit || !str_starts(*path == '/' ? path : "/", list[i].path)) continue;
        out->n = 0;
        if (parameter(url, list[i].param, out) && (str_istarts(out->p, "http://") || str_istarts(out->p, "https://"))) return true;
    }
    const char *v = NULL;
    out->n = 0;
    if (below(host, "awstrack.me") && str_starts(path, "/L0/")) v = path + 4;                       // …/L0/https:%2F%2Fexample.com%2F/1/…
    else if (below(host, "redditmail.com") && str_starts(path, "/CL0/")) v = path + 5;
    if (v) percent(v, strcspn(v, "/") > 6 ? strcspn(v, "/") : strlen(v), false, out);
    else if (!strcmp(host, "urldefense.com") && str_starts(path, "/v3/__")) {
        const char *e = strstr(path + 6, "__;");
        if (e) buf_add(out, path + 6, (size_t)(e - path - 6));
    } else if (!strcmp(host, "urldefense.proofpoint.com") && str_starts(path, "/v2/")) {
        Buf raw = {0};
        if (parameter(url, "u", &raw)) {
            for (size_t i = 0; i < raw.n; i++) if (raw.p[i] == '-') raw.p[i] = '%'; else if (raw.p[i] == '_') raw.p[i] = '/';
            percent(raw.p, raw.n, false, out);
        }
        buf_free(&raw);
    }
    return out->n && (str_istarts(out->p, "http://") || str_istarts(out->p, "https://"));
}
bool link_clean(const char *url, Buf *out) {
    out->n = 0;
    bool changed = false;
    Buf cur = {0}, next = {0};
    buf_str(&cur, url);
    buf_add(&cur, "", 0);
    if (str_istarts(url, "http://") || str_istarts(url, "https://")) {
        for (int i = 0; i < 4 && unwrap(cur.p, &next); i++) { // one may hide behind another
            Buf t = cur;
            cur = next;
            next = t;
            next.n = 0;
            changed = true;
        }
        const char *q = strchr(cur.p, '?'), *hash = strchr(cur.p, '#');
        if (q && (!hash || q < hash)) {
            const char *end = hash ? hash : cur.p + cur.n;
            buf_add(out, cur.p, (size_t)(q - cur.p));
            char sep = '?';
            char host[300];
            bool tube = url_host(cur.p, host, sizeof host) && (below(host, "youtu.be") || below(host, "youtube.com") || below(host, "spotify.com"));
            for (const char *s = q + 1; s < end;) {
                const char *e = s;
                while (e < end && *e != '&') e++;
                const char *eq = memchr(s, '=', (size_t)(e - s));
                size_t nn = (size_t)((eq ? eq : e) - s);
                if (tracking_param(s, nn) || (tube && nn == 2 && !memcmp(s, "si", 2))) changed = true;
                else if (e > s) { buf_ch(out, sep); buf_add(out, s, (size_t)(e - s)); sep = '&'; }
                s = e + 1;
            }
            if (hash) buf_str(out, hash);
        } else buf_add(out, cur.p, cur.n);
        const char *frag = strstr(out->p, "#:~:text="); // points into the page, not at the reader: stays
        const char *f = frag ? NULL : strchr(out->p, '#');
        if (f && str_istarts(f, "#utm_")) { out->n = (size_t)(f - out->p); out->p[out->n] = 0; changed = true; }
    } else buf_add(out, cur.p, cur.n);
    buf_free(&cur);
    buf_free(&next);
    return changed;
}
