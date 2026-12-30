// A reader for XKB keymaps in the text form that compositors send. Only what
// a client needs: which symbols a key has, and which modifiers choose among
// them. The compositor carries out the actions.
#include "wl/keymap.h"
#include "wl/wl.h"

enum { CODE_MAX = 4096, GROUP_MAX = 32, LEVEL_MAX = 64, VMOD_MAX = 32 };
enum { NAMES_MAX = 16384, TYPES_MAX = 512, ENTRIES_MAX = 512, INTERPRETS_MAX = 2048 }; // far above any real keymap: they bound the searches
enum { M_SHIFT = 1, M_LOCK = 2, M_CTRL = 4, M_ALT = 8, M_SUPER = 64 };

typedef struct { u32 real, virt; } Mods; // real modifiers, and a set of virtual ones by number
typedef struct { Mods mods, keep; int level; u32 mask, keep_mask; bool off; } Entry;
typedef struct { char *name; Mods mods; u32 mask; Vec(Entry) entries; } KeyType;
typedef struct { int type, first, n; } Group; // its symbols are syms[first .. first+n)
typedef struct {
    Vec(Group) groups;
    u32 modmap, vmodmap;
    bool vmods_given;
    signed char repeat; // -1: as the interpretation says
    int out_of_range;   // 0 wrap, 1 clamp, 2 + g: go to group g
} Key;
typedef struct { Sym sym; int match; u32 mods; int vmod; bool level_one, repeat; } Interpret;
typedef struct { u64 name; u32 code; } KeyName;
typedef struct { Sym sym; u32 mod; } SymMod;

struct Keymap {
    Key *keys[CODE_MAX];
    Vec(KeyType) types;
    Vec(Sym) syms;
    Vec(Sym) lists; // for SYM_LIST: a count, then the symbols
    u32 alt, super, latin; // masks of the two modifiers; the groups with Latin letters
    int ngroups;
};

// ── Tokens ──────────────────────────────────────────────────────
enum { T_END, T_NAME, T_STRING, T_KEY, T_NUMBER, T_OTHER };
typedef struct {
    const char *p, *end;
    int type, ch; // of the current token; ch for T_OTHER
    const char *s;
    size_t n;
    u32 number;
    Keymap *k;
    struct { char *name; u32 map; } vmod[VMOD_MAX];
    int nvmods;
    Vec(KeyName) names;
    Vec(Interpret) interprets;
    Interpret defaults;
    Vec(SymMod) symmods; // modifier_map entries that name a symbol
} Parser;

static bool is_name(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

static void next(Parser *p) {
    for (; p->p < p->end; p->p++) {
        if (*p->p == '#' || (*p->p == '/' && p->p + 1 < p->end && p->p[1] == '/')) while (p->p < p->end && *p->p != '\n') p->p++;
        else if (!(*p->p == ' ' || (*p->p >= '\t' && *p->p <= '\r'))) break;
        if (p->p >= p->end) break;
    }
    p->s = p->p;
    p->n = 0;
    p->ch = 0;
    if (p->p >= p->end) { p->type = T_END; return; }
    char c = *p->p;
    if (c == '"' || c == '<') {
        const char *q = memchr(p->p + 1, c == '"' ? '"' : '>', (size_t)(p->end - p->p - 1));
        if (!q) { p->p = p->end; p->type = T_END; return; }
        p->type = c == '"' ? T_STRING : T_KEY;
        p->s++;
        p->n = (size_t)(q - p->s);
        p->p = q + 1;
    } else if (is_name(c)) {
        while (p->p < p->end && is_name(*p->p)) p->p++;
        p->n = (size_t)(p->p - p->s);
        p->type = T_NAME;
        if (c >= '0' && c <= '9' && p->n < 16) {
            char t[16] = {0}, *stop;
            memcpy(t, p->s, p->n);
            unsigned long v = strtoul(t, &stop, 0);
            if (!*stop) { p->type = T_NUMBER; p->number = v > UINT32_MAX ? UINT32_MAX : (u32)v; }
        }
    } else {
        p->type = T_OTHER;
        p->ch = (u8)c;
        p->n = 1;
        p->p++;
    }
}
static bool at(const Parser *p, int ch) { return p->type == T_OTHER && p->ch == ch; }
static bool take(Parser *p, int ch) {
    if (!at(p, ch)) return false;
    next(p);
    return true;
}
static bool word(const Parser *p, const char *w) { return p->type == T_NAME && p->n == strlen(w) && !strncasecmp(p->s, w, p->n); }
static bool take_word(Parser *p, const char *w) {
    if (!word(p, w)) return false;
    next(p);
    return true;
}
// Goes to the first of the characters in `stop` outside of any brackets, or before a bracket that closes ours
static void skip_to(Parser *p, const char *stop) {
    for (int depth = 0; p->type != T_END; next(p)) {
        if (p->type != T_OTHER) continue;
        if (!depth && strchr(stop, p->ch)) return;
        if (strchr("{[(", p->ch)) depth++;
        else if (strchr("}])", p->ch) && --depth < 0) return;
    }
}
static void close_body(Parser *p) {
    skip_to(p, "}");
    take(p, '}');
}
static void end_statement(Parser *p) {
    skip_to(p, ";");
    if (!take(p, ';') && p->type != T_END && !at(p, '}')) next(p); // a stray closing bracket
}
static u64 token_hash(const Parser *p) { return hash_bytes(p->s, p->n, 7); }

// ── Modifiers ───────────────────────────────────────────────────
static int vmod(Parser *p, const char *s, size_t n, bool add) {
    for (int i = 0; i < p->nvmods; i++) if (strlen(p->vmod[i].name) == n && !strncasecmp(p->vmod[i].name, s, n)) return i;
    if (!add || p->nvmods == VMOD_MAX) return -1;
    p->vmod[p->nvmods].name = xstrndup(s, n);
    return p->nvmods++;
}
static int real_mod(const char *s, size_t n) {
    static const char *const names[] = {"Shift", "Lock", "Control", "Mod1", "Mod2", "Mod3", "Mod4", "Mod5"};
    for (int i = 0; i < COUNT(names); i++) if (strlen(names[i]) == n && !strncasecmp(names[i], s, n)) return i;
    return -1;
}
static Mods mods_expr(Parser *p) { // Shift+LevelThree, none, all, 0x10
    Mods m = {0};
    bool minus = false;
    for (;; minus = at(p, '-'), next(p)) {
        Mods t = {0};
        if (p->type == T_NUMBER) t.real = p->number;
        else if (word(p, "all")) t.real = 0xFF;
        else if (p->type == T_NAME && !word(p, "none")) {
            int r = real_mod(p->s, p->n), v = r < 0 ? vmod(p, p->s, p->n, false) : -1;
            if (r >= 0) t.real = 1u << r;
            if (v >= 0) t.virt = 1u << v;
        } else if (p->type != T_NAME) return m;
        if (minus) { m.real &= ~t.real; m.virt &= ~t.virt; }
        else { m.real |= t.real; m.virt |= t.virt; }
        next(p);
        if (!at(p, '+') && !at(p, '-')) return m;
    }
}
static void virtual_modifiers(Parser *p) {
    do {
        if (p->type != T_NAME) break;
        int v = vmod(p, p->s, p->n, true);
        next(p);
        if (!take(p, '=')) continue;
        Mods m = mods_expr(p);
        if (v >= 0) p->vmod[v].map |= m.real;
    } while (take(p, ','));
    end_statement(p);
}
static u32 resolve(const Parser *p, Mods m) {
    u32 r = m.real;
    for (int i = 0; i < p->nvmods; i++) if (m.virt >> i & 1) r |= p->vmod[i].map;
    return r;
}
static int level(Parser *p) { // 2 or Level2, from 0
    u32 v = 0;
    if (p->type == T_NUMBER) v = p->number;
    else if (p->type == T_NAME && p->n > 5 && p->n < 8 && !strncasecmp(p->s, "level", 5)) v = (u32)atoi((char[]){p->s[5], p->n > 6 ? p->s[6] : 0, 0});
    next(p);
    return v >= 1 && v <= LEVEL_MAX ? (int)v - 1 : 0;
}
static bool truth(Parser *p) {
    bool yes = word(p, "true") || word(p, "yes") || word(p, "on");
    next(p);
    return yes;
}

// ── Key codes ───────────────────────────────────────────────────
static u32 code_named(const Parser *p, u64 name) {
    for (int i = p->names.n - 1; i >= 0; i--) if (p->names.v[i].name == name) return p->names.v[i].code;
    return 0;
}
static void keycodes(Parser *p) {
    while (p->type != T_END && !at(p, '}')) {
        bool alias = take_word(p, "alias");
        if (p->type == T_KEY) {
            u64 name = token_hash(p);
            next(p);
            u32 code = 0;
            if (take(p, '=')) code = alias ? (p->type == T_KEY ? code_named(p, token_hash(p)) : 0) : p->type == T_NUMBER ? p->number : 0;
            if (code && code < CODE_MAX && p->names.n < NAMES_MAX) vec_push(&p->names, ((KeyName){name, code}));
        }
        end_statement(p);
    }
}

// ── Types ───────────────────────────────────────────────────────
static int find_type(const Keymap *k, const char *s, size_t n) {
    for (int i = k->types.n - 1; i >= 0; i--) if (strlen(k->types.v[i].name) == n && !memcmp(k->types.v[i].name, s, n)) return i;
    return -1;
}
static Entry *type_entry(KeyType *t, Mods m) {
    for (int i = 0; i < t->entries.n; i++) if (!memcmp(&t->entries.v[i].mods, &m, sizeof m)) return &t->entries.v[i];
    vec_push(&t->entries, ((Entry){.mods = m}));
    return &t->entries.v[t->entries.n - 1];
}
static void type_body(Parser *p, KeyType *t) {
    while (p->type != T_END && !at(p, '}') && t->entries.n < ENTRIES_MAX) {
        if (take_word(p, "modifiers")) {
            if (take(p, '=')) t->mods = mods_expr(p);
        } else if (word(p, "map") || word(p, "preserve")) {
            bool map = word(p, "map");
            next(p);
            if (take(p, '[')) {
                Mods m = mods_expr(p);
                if (take(p, ']') && take(p, '=')) {
                    Entry *e = type_entry(t, m);
                    if (map) e->level = level(p);
                    else e->keep = mods_expr(p);
                }
            }
        }
        end_statement(p);
    }
}
static void types(Parser *p) {
    while (p->type != T_END && !at(p, '}')) {
        if (take_word(p, "virtual_modifiers")) { virtual_modifiers(p); continue; }
        if (take_word(p, "type") && p->type == T_STRING && p->k->types.n < TYPES_MAX) {
            KeyType t = {.name = xstrndup(p->s, p->n)};
            next(p);
            if (take(p, '{')) { type_body(p, &t); close_body(p); }
            vec_push(&p->k->types, t);
        }
        end_statement(p);
    }
}
// For keymaps that rely on the types that every server knows
static void common_types(Keymap *k) {
    static const struct { const char *name; u32 mods; u32 map[6][2]; } known[] = {
        {"ONE_LEVEL", 0, {{0}}},
        {"TWO_LEVEL", M_SHIFT, {{M_SHIFT, 1}}},
        {"ALPHABETIC", M_SHIFT | M_LOCK, {{M_SHIFT, 1}, {M_LOCK, 1}}},
        {"KEYPAD", M_SHIFT | 16, {{M_SHIFT, 1}, {16, 1}}},
        {"FOUR_LEVEL", M_SHIFT | 128, {{M_SHIFT, 1}, {128, 2}, {M_SHIFT | 128, 3}}},
        {"FOUR_LEVEL_ALPHABETIC", M_SHIFT | M_LOCK | 128, {{M_SHIFT, 1}, {M_LOCK, 1}, {128, 2}, {M_SHIFT | 128, 3}, {M_LOCK | 128, 3},
                                                           {M_SHIFT | M_LOCK | 128, 2}}},
        {"FOUR_LEVEL_SEMIALPHABETIC", M_SHIFT | M_LOCK | 128, {{M_SHIFT, 1}, {M_LOCK, 1}, {128, 2}, {M_SHIFT | 128, 3}, {M_LOCK | 128, 2},
                                                               {M_SHIFT | M_LOCK | 128, 3}}},
        {"FOUR_LEVEL_KEYPAD", M_SHIFT | 16 | 128, {{M_SHIFT, 1}, {16, 1}, {128, 2}, {M_SHIFT | 128, 3}, {16 | 128, 3}, {M_SHIFT | 16 | 128, 2}}},
    };
    for (int i = 0; i < COUNT(known); i++) {
        if (find_type(k, known[i].name, strlen(known[i].name)) >= 0) continue;
        KeyType t = {.name = xstrdup(known[i].name), .mods.real = known[i].mods};
        for (int j = 0; j < COUNT(known[i].map) && known[i].map[j][0]; j++) {
            Entry e = {.mods.real = known[i].map[j][0], .level = (int)known[i].map[j][1]};
            if (!strcmp(t.name, "FOUR_LEVEL_SEMIALPHABETIC") && j >= 4) e.keep.real = M_LOCK;
            vec_push(&t.entries, e);
        }
        vec_push(&k->types, t);
    }
}

// ── Compatibility: how virtual modifiers and repeat follow from symbols ─
enum { ANY_OR_NONE, NONE_OF, ANY_OF, ALL_OF, EXACTLY };

static void interpret_body(Parser *p, Interpret *in) {
    while (p->type != T_END && !at(p, '}')) {
        if (take_word(p, "virtualModifier") || take_word(p, "virtualMod")) {
            if (take(p, '=') && p->type == T_NAME) in->vmod = vmod(p, p->s, p->n, false);
        } else if (take_word(p, "useModMapMods") || take_word(p, "useModMap")) {
            if (take(p, '=')) in->level_one = word(p, "level1") || word(p, "levelone");
        } else if (take_word(p, "repeat")) {
            if (take(p, '=')) in->repeat = truth(p);
        }
        end_statement(p);
    }
}
static void interpret(Parser *p) {
    if (take(p, '.')) { // defaults for those that follow
        if (word(p, "repeat") || word(p, "useModMapMods")) {
            bool repeat = word(p, "repeat");
            next(p);
            if (!take(p, '=')) return;
            if (repeat) p->defaults.repeat = truth(p);
            else p->defaults.level_one = word(p, "level1") || word(p, "levelone");
        }
        return;
    }
    Interpret in = p->defaults;
    in.sym = word(p, "Any") ? 0 : sym_from_name(p->s, p->n);
    in.match = ANY_OR_NONE;
    in.vmod = -1;
    next(p);
    if (take(p, '+')) {
        static const char *const ops[] = {"AnyOfOrNone", "NoneOf", "AnyOf", "AllOf", "Exactly"};
        int op = -1;
        for (int i = 0; i < COUNT(ops); i++) if (word(p, ops[i])) op = i;
        if (op >= 0) next(p);
        if (op >= 0 && take(p, '(')) { in.mods = mods_expr(p).real; take(p, ')'); }
        else { in.mods = mods_expr(p).real; op = EXACTLY; }
        in.match = op;
    }
    if (take(p, '{')) { interpret_body(p, &in); close_body(p); }
    if (p->interprets.n < INTERPRETS_MAX) vec_push(&p->interprets, in);
}
static void compat(Parser *p) {
    while (p->type != T_END && !at(p, '}')) {
        if (take_word(p, "virtual_modifiers")) { virtual_modifiers(p); continue; }
        if (take_word(p, "interpret")) interpret(p);
        end_statement(p);
    }
}

// ── Symbols ─────────────────────────────────────────────────────
static Group *group_at(Key *key, int g) {
    while (key->groups.n <= g) vec_push(&key->groups, ((Group){.type = -1}));
    return &key->groups.v[g];
}
static Sym symbol(Parser *p) {
    if (p->type != T_NAME && p->type != T_NUMBER) return 0;
    return sym_from_name(p->s, p->n);
}
static Sym symbol_list(Parser *p) { // { a, b }
    int start = p->k->lists.n;
    vec_push(&p->k->lists, 0);
    while (p->type != T_END && !at(p, '}')) {
        Sym s = symbol(p);
        if (s) vec_push(&p->k->lists, s);
        next(p);
    }
    take(p, '}');
    int n = p->k->lists.n - start - 1;
    if (n > 1 && start < 0x1FFFFF) { p->k->lists.v[start] = (Sym)n; return SYM_LIST | (Sym)start; }
    Sym only = n ? p->k->lists.v[start + 1] : 0;
    p->k->lists.n = start;
    return only;
}
// [ a, A ]; false for a list of actions
static bool symbols_into(Parser *p, Group *g) {
    int first = p->k->syms.n;
    if (!take(p, '[')) return false;
    bool actions = false;
    for (int n = 0; p->type != T_END && !at(p, ']') && !at(p, '}'); n++) {
        Sym s = 0;
        if (take(p, '{')) s = symbol_list(p);
        else if (!at(p, ',')) { s = symbol(p); next(p); }
        if (at(p, '(')) actions = true;
        if (n < LEVEL_MAX) vec_push(&p->k->syms, s);
        skip_to(p, ",]");
        take(p, ',');
    }
    take(p, ']');
    if (actions) { p->k->syms.n = first; return false; }
    g->first = first;
    g->n = p->k->syms.n - first;
    return true;
}
static int group_index(Parser *p) { // [1] or [Group1]; 0 when missing
    if (!take(p, '[')) return -1;
    u32 v = p->type == T_NUMBER ? p->number : 0;
    if (p->type == T_NAME && p->n > 5 && p->n < 8 && !strncasecmp(p->s, "group", 5)) v = (u32)atoi((char[]){p->s[5], p->n > 6 ? p->s[6] : 0, 0});
    skip_to(p, "]");
    take(p, ']');
    return v >= 1 && v <= GROUP_MAX ? (int)v - 1 : GROUP_MAX;
}
static void key_body(Parser *p, Key *key) {
    int unnamed = 0, all_types = -1;
    while (p->type != T_END && !at(p, '}')) {
        if (at(p, '[')) {
            if (unnamed < GROUP_MAX && symbols_into(p, group_at(key, unnamed))) unnamed++;
        } else if (take_word(p, "type")) {
            int g = group_index(p);
            if (take(p, '=') && p->type == T_STRING) {
                int t = find_type(p->k, p->s, p->n);
                if (g < 0) all_types = t;
                else if (g < GROUP_MAX) group_at(key, g)->type = t;
            }
        } else if (take_word(p, "symbols")) {
            int g = group_index(p);
            if (g < 0) g = unnamed++;
            if (take(p, '=') && g < GROUP_MAX) symbols_into(p, group_at(key, g));
        } else if (take_word(p, "repeat") || take_word(p, "repeats") || take_word(p, "repeating")) {
            if (take(p, '=')) key->repeat = truth(p);
        } else if (take_word(p, "virtualMods") || take_word(p, "vmods") || take_word(p, "virtualModifiers")) {
            if (take(p, '=')) { key->vmodmap = mods_expr(p).virt; key->vmods_given = true; }
        } else if (word(p, "groupsClamp") || word(p, "clampGroups")) key->out_of_range = 1;
        else if (take_word(p, "groupsRedirect") || take_word(p, "redirectGroups")) {
            if (take(p, '=') && p->type == T_NUMBER && p->number >= 1 && p->number <= GROUP_MAX) key->out_of_range = 1 + (int)p->number;
        }
        skip_to(p, ",");
        if (!take(p, ',') && !at(p, '}')) next(p);
    }
    for (int i = 0; i < key->groups.n; i++) if (key->groups.v[i].type < 0) key->groups.v[i].type = all_types;
}
static void free_key(Key *key) { if (key) vec_free(&key->groups); free(key); }

static void modifier_map(Parser *p) {
    int r = p->type == T_NAME ? real_mod(p->s, p->n) : -1;
    next(p);
    if (!take(p, '{')) return;
    while (p->type != T_END && !at(p, '}')) {
        if (r >= 0 && p->type == T_KEY) {
            Key *key = p->k->keys[code_named(p, token_hash(p))];
            if (key) key->modmap |= 1u << r;
        } else if (r >= 0 && p->type == T_NAME) vec_push(&p->symmods, ((SymMod){symbol(p), 1u << r}));
        next(p);
    }
    close_body(p);
}
static void symbols(Parser *p) {
    while (p->type != T_END && !at(p, '}')) {
        if (take_word(p, "virtual_modifiers")) { virtual_modifiers(p); continue; }
        if (take_word(p, "key") && p->type == T_KEY) {
            u32 code = code_named(p, token_hash(p));
            next(p);
            if (code && take(p, '{')) {
                Key *key = xcalloc(1, sizeof *key);
                key->repeat = -1;
                key_body(p, key);
                close_body(p);
                if (p->k->keys[code]) key->modmap = p->k->keys[code]->modmap;
                free_key(p->k->keys[code]);
                p->k->keys[code] = key;
            }
        } else if (take_word(p, "modifier_map") || take_word(p, "modmap")) modifier_map(p);
        end_statement(p);
    }
}

// ── Putting it together ─────────────────────────────────────────
static bool is_lower(Sym s) { return s && s < 0x110000 && (cp_upper(s) != s || s == 0x10FC); }
static bool cased(Sym a, Sym b) { // a small letter, then a capital
    return is_lower(a) && b && b < 0x110000 && (cp_lower(b) != b || cp_upper(a) == b || b == 0x3F4);
}

static const char *natural_type(const Sym *s, int n) {
    if (n <= 1) return "ONE_LEVEL";
    bool letter = cased(s[0], s[1]), pad = (s[0] | s[1]) & SYM_KEYPAD && !((s[0] | s[1]) & SYM_OTHER);
    if (n == 2) return letter ? "ALPHABETIC" : pad ? "KEYPAD" : "TWO_LEVEL";
    if (n > 4) return "ONE_LEVEL";
    if (letter) return n == 4 && cased(s[2], s[3]) ? "FOUR_LEVEL_ALPHABETIC" : "FOUR_LEVEL_SEMIALPHABETIC";
    return pad ? "FOUR_LEVEL_KEYPAD" : "FOUR_LEVEL";
}
static bool matches(const Interpret *in, u32 mods) {
    switch (in->match) {
    case NONE_OF: return !(in->mods & mods);
    case ANY_OF: return in->mods & mods;
    case ALL_OF: return (in->mods & mods) == in->mods;
    case EXACTLY: return in->mods == mods;
    default: return !in->mods || in->mods & mods || !mods;
    }
}
static const Interpret *find_interpret(const Parser *p, Sym s, u32 modmap, bool level_one) {
    for (int i = 0; i < p->interprets.n; i++) {
        const Interpret *in = &p->interprets.v[i];
        if (in->sym && in->sym != s) continue;
        if (matches(in, in->level_one && !level_one ? 0 : modmap)) return in;
    }
    return NULL;
}
static void apply_interprets(Parser *p, Key *key) {
    for (int g = 0; g < key->groups.n; g++) {
        for (int l = 0; l < key->groups.v[g].n; l++) {
            Sym s = p->k->syms.v[key->groups.v[g].first + l];
            bool first = !g && !l;
            const Interpret *in = s ? find_interpret(p, s, key->modmap, l == 0) : NULL;
            if (first && key->repeat < 0) key->repeat = s && (!in || in->repeat);
            if (in && in->vmod >= 0 && !key->vmods_given && (first || !in->level_one)) key->vmodmap |= 1u << in->vmod;
        }
    }
    if (key->repeat < 0) key->repeat = 1;
}
static void finish(Parser *p) {
    Keymap *k = p->k;
    common_types(k);
    int letters[GROUP_MAX] = {0};
    for (int c = 0; c < CODE_MAX; c++) {
        Key *key = k->keys[c];
        if (!key) continue;
        for (int g = 0; g < key->groups.n; g++) {
            Group *gr = &key->groups.v[g];
            const Sym *s = k->syms.v + gr->first;
            if (!gr->n) s = &(Sym){0};
            if (gr->type < 0) { const char *t = natural_type(s, gr->n); gr->type = find_type(k, t, strlen(t)); }
            if (gr->n && s[0] >= 'a' && s[0] <= 'z') letters[g]++;
        }
        k->ngroups = MAX(k->ngroups, key->groups.n);
        for (int i = 0; i < p->symmods.n; i++)
            if (key->groups.n && key->groups.v[0].n && k->syms.v[key->groups.v[0].first] == p->symmods.v[i].sym) key->modmap |= p->symmods.v[i].mod;
        apply_interprets(p, key);
    }
    for (int g = 0; g < GROUP_MAX; g++) if (letters[g] >= 20) k->latin |= 1u << g;
    // A virtual modifier is whatever real ones its keys have
    for (int c = 0; c < CODE_MAX; c++) {
        if (!k->keys[c]) continue;
        for (int v = 0; v < p->nvmods; v++) if (k->keys[c]->vmodmap >> v & 1) p->vmod[v].map |= k->keys[c]->modmap;
    }
    for (int i = 0; i < k->types.n; i++) {
        KeyType *t = &k->types.v[i];
        t->mask = resolve(p, t->mods);
        for (int j = 0; j < t->entries.n; j++) {
            Entry *e = &t->entries.v[j];
            e->mask = resolve(p, e->mods);
            e->keep_mask = resolve(p, e->keep);
            e->off = !e->mask && (e->mods.real || e->mods.virt); // needs a modifier that no key has
        }
    }
    int alt = vmod(p, "Alt", 3, false), super = vmod(p, "Super", 5, false);
    k->alt = alt >= 0 && p->vmod[alt].map ? p->vmod[alt].map : M_ALT;
    k->super = super >= 0 && p->vmod[super].map ? p->vmod[super].map : M_SUPER;
}

Keymap *keymap_parse(const char *text, size_t n) {
    Parser p = {.p = text, .end = text + strnlen(text, n), .k = xcalloc(1, sizeof(Keymap))};
    next(&p);
    bool any = false;
    while (p.type != T_END) {
        void (*body)(Parser *) = word(&p, "xkb_keycodes") ? keycodes : word(&p, "xkb_types") ? types :
            word(&p, "xkb_compatibility") || word(&p, "xkb_compat") || word(&p, "xkb_compatibility_map") ? compat :
            word(&p, "xkb_symbols") ? symbols : NULL;
        next(&p); // also passes flags, the outer xkb_keymap { and its end
        if (!body) continue;
        if (p.type == T_STRING) next(&p);
        if (!take(&p, '{')) continue;
        body(&p);
        any |= body == symbols;
    }
    if (any) finish(&p);
    for (int i = 0; i < p.nvmods; i++) free(p.vmod[i].name);
    vec_free(&p.names);
    vec_free(&p.interprets);
    vec_free(&p.symmods);
    if (any && p.k->ngroups) return p.k;
    keymap_free(p.k);
    return NULL;
}
void keymap_free(Keymap *k) {
    if (!k) return;
    for (int i = 0; i < CODE_MAX; i++) free_key(k->keys[i]);
    for (int i = 0; i < k->types.n; i++) { free(k->types.v[i].name); vec_free(&k->types.v[i].entries); }
    vec_free(&k->types);
    vec_free(&k->syms);
    vec_free(&k->lists);
    free(k);
}

// ── Using it ────────────────────────────────────────────────────
static const Group *key_group(const Keymap *k, u32 code, u32 group) {
    const Key *key = k && code < CODE_MAX ? k->keys[code] : NULL;
    if (!key || !key->groups.n) return NULL;
    u32 n = (u32)key->groups.n;
    group %= (u32)k->ngroups;
    if (group >= n) {
        if (key->out_of_range == 1) group = n - 1;
        else if (key->out_of_range > 1) group = (u32)key->out_of_range - 2 < n ? (u32)key->out_of_range - 2 : 0;
        else group %= n;
    }
    return &key->groups.v[group];
}
int keymap_syms(const Keymap *k, u32 code, u32 mods, u32 group, Sym *out, int max, u32 *consumed) {
    const Group *g = key_group(k, code, group);
    if (consumed) *consumed = 0;
    if (!g) return 0;
    const KeyType *t = &k->types.v[g->type];
    int lvl = 0;
    u32 used = t->mask;
    for (int i = 0; i < t->entries.n; i++) {
        const Entry *e = &t->entries.v[i];
        if (e->off || e->mask != (mods & t->mask)) continue;
        lvl = e->level;
        used &= ~e->keep_mask;
        break;
    }
    if (consumed) *consumed = used;
    Sym s = lvl < g->n ? k->syms.v[g->first + lvl] : 0;
    if (!s || max < 1) return 0;
    if (s & SYM_LIST && !(s & SYM_OTHER)) {
        const Sym *list = &k->lists.v[SYM_VALUE(s)];
        int n = MIN((int)list[0], max);
        memcpy(out, list + 1, (size_t)n * sizeof *out);
        return n;
    }
    // Caps Lock makes capitals even where the layout does not say so
    if (mods & M_LOCK && !(used & M_LOCK) && s < 0x110000) s = cp_upper(s);
    out[0] = s;
    return 1;
}
Sym keymap_sym(const Keymap *k, u32 code, u32 mods, u32 group, u32 *consumed) {
    Sym s[1];
    return keymap_syms(k, code, mods, group, s, 1, consumed) ? s[0] : 0;
}
u32 keymap_base(const Keymap *k, u32 code, u32 group) {
    Sym s = keymap_sym(k, code, 0, group, NULL);
    if (!s || s & (SYM_OTHER | SYM_DEAD | SYM_COMPOSE)) return 0;
    s = SYM_VALUE(s);
    return s < 0x110000 && s >= 0x20 && s != KEY_DELETE ? cp_lower(s) : 0;
}
u32 keymap_latin(const Keymap *k, u32 code, u32 group) {
    if (!k) return 0;
    u32 own = keymap_base(k, code, group);
    if ((group < 32 && k->latin >> group & 1) || (own >= 'a' && own <= 'z') || (own >= '0' && own <= '9')) return own; // also in the few keys a tool brings along
    for (u32 g = 0; g < 32; g++) if (k->latin >> g & 1) return keymap_base(k, code, g);
    // Only a Georgian or a Russian layout: the letters printed on most keyboards
    static const struct { u32 first; const char *row; } rows[] = {{10, "1234567890-="}, {24, "qwertyuiop[]"}, {38, "asdfghjkl;'`"}, {51, "\\zxcvbnm,./"}};
    for (int i = 0; i < COUNT(rows); i++) if (code >= rows[i].first && code < rows[i].first + strlen(rows[i].row)) return (u8)rows[i].row[code - rows[i].first];
    return keymap_base(k, code, group);
}
int keymap_mods(const Keymap *k, u32 mods) {
    u32 alt = k ? k->alt : M_ALT, super = k ? k->super : M_SUPER;
    return (mods & M_SHIFT ? MOD_SHIFT : 0) | (mods & M_CTRL ? MOD_CTRL : 0) | (mods & alt ? MOD_ALT : 0) | (mods & super ? MOD_SUPER : 0);
}
bool keymap_repeats(const Keymap *k, u32 code) { return k && code < CODE_MAX && k->keys[code] && k->keys[code]->repeat; }
