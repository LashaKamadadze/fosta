// PDF: functions and colour spaces.
#include "pim/pdf_priv.h"
#include <math.h>

// ── Functions ───────────────────────────────────────────────────
enum { MANY = 32 };
typedef struct { u8 op; int skip; double v; } PsOp; // skip: where to go on
struct Fn {
    int type, m, n; // inputs, outputs
    double domain[2 * MANY], range[2 * MANY];
    bool ranged;
    // 0: samples
    int size[8], bits;
    double encode[2 * MANY], decode[2 * MANY];
    const u8 *samples;
    size_t bytes;
    // 2: a power
    double c0[MANY], c1[MANY], power;
    // 3: others, one after the other; also several functions side by side (type -1)
    const Fn **parts;
    double *bounds;
    int k;
    // 4: a small program
    PsOp *code;
    int codes;
};
typedef enum {
    PS_PUSH, PS_JUMP, PS_UNLESS, // `cond {a} {b} ifelse` is: unless skip to b; a; jump over b
    PS_ABS, PS_ADD, PS_AND, PS_ATAN, PS_BITSHIFT, PS_CEILING, PS_COPY, PS_COS, PS_CVI, PS_CVR, PS_DIV, PS_DUP, PS_EQ, PS_EXCH, PS_EXP, PS_FALSE,
    PS_FLOOR, PS_GE, PS_GT, PS_IDIV, PS_INDEX, PS_LE, PS_LN, PS_LOG, PS_LT, PS_MOD, PS_MUL, PS_NE, PS_NEG, PS_NOT, PS_OR, PS_POP, PS_ROLL,
    PS_ROUND, PS_SIN, PS_SQRT, PS_SUB, PS_TRUE, PS_TRUNCATE, PS_XOR
} PsCode;
static const char *const PS_NAMES[] = {"abs", "add", "and", "atan", "bitshift", "ceiling", "copy", "cos", "cvi", "cvr", "div", "dup", "eq", "exch",
    "exp", "false", "floor", "ge", "gt", "idiv", "index", "le", "ln", "log", "lt", "mod", "mul", "ne", "neg", "not", "or", "pop", "roll", "round",
    "sin", "sqrt", "sub", "true", "truncate", "xor"};
typedef Vec(PsOp) PsOps;
static bool ps_block(Pdf *p, Lex *l, PsOps *o, int depth) { // up to the closing brace
    int start[2] = {0}, blocks = 0; // the two braces before if and ifelse
    while (depth < 30 && o->n < 20000) {
        Obj w = pdf_lex(p, l, &p->mem, false, 0);
        if (w.kind == O_INT || w.kind == O_REAL) { vec_push(o, ((PsOp){.op = PS_PUSH, .v = pdf_num(&w, 0)})); continue; }
        if (w.kind == O_BOOL) { vec_push(o, ((PsOp){.op = PS_PUSH, .v = (double)w.i})); continue; }
        if (w.kind != O_OP) return false;
        if (!strcmp(w.s, "}")) return true;
        if (!strcmp(w.s, "{")) {
            if (blocks == 2) return false;
            start[blocks++] = o->n;
            vec_push(o, ((PsOp){.op = PS_UNLESS}));
            if (!ps_block(p, l, o, depth + 1)) return false;
            continue;
        }
        if (!strcmp(w.s, "if") && blocks == 1) o->v[start[0]].skip = o->n;
        else if (!strcmp(w.s, "ifelse") && blocks == 2) { o->v[start[0]].skip = start[1] + 1; o->v[start[1]].op = PS_JUMP; o->v[start[1]].skip = o->n; }
        else {
            int i = 0;
            while (i < COUNT(PS_NAMES) && strcmp(w.s, PS_NAMES[i])) i++;
            if (i == COUNT(PS_NAMES) || blocks) return false;
            vec_push(o, ((PsOp){.op = (u8)(PS_ABS + i)}));
        }
        blocks = 0;
    }
    return false;
}
static int ps_run(const Fn *f, const double *in, double *out) {
    double s[128];
    int n = 0;
    for (int i = 0; i < f->m; i++) s[n++] = in[i];
    for (int i = 0; i < f->codes; i++) {
        const PsOp *o = &f->code[i];
        static const u8 need[] = {[PS_UNLESS] = 1, [PS_ABS] = 1, [PS_ADD] = 2, [PS_AND] = 2, [PS_ATAN] = 2, [PS_BITSHIFT] = 2, [PS_CEILING] = 1, [PS_COPY] = 1,
            [PS_COS] = 1, [PS_CVI] = 1, [PS_CVR] = 1, [PS_DIV] = 2, [PS_DUP] = 1, [PS_EQ] = 2, [PS_EXCH] = 2, [PS_EXP] = 2, [PS_FLOOR] = 1, [PS_GE] = 2, [PS_GT] = 2,
            [PS_IDIV] = 2, [PS_INDEX] = 1, [PS_LE] = 2, [PS_LN] = 1, [PS_LOG] = 1, [PS_LT] = 2, [PS_MOD] = 2, [PS_MUL] = 2, [PS_NE] = 2, [PS_NEG] = 1, [PS_NOT] = 1,
            [PS_OR] = 2, [PS_POP] = 1, [PS_ROLL] = 2, [PS_ROUND] = 1, [PS_SIN] = 1, [PS_SQRT] = 1, [PS_SUB] = 2, [PS_TRUNCATE] = 1, [PS_XOR] = 2};
        if (n < (o->op < COUNT(need) ? need[o->op] : 0) || n > 100) break;
        double a = n ? s[n - 1] : 0, b = n > 1 ? s[n - 2] : 0; // a on top
        i64 ia = (i64)CLAMP(a, -2e9, 2e9), ib = (i64)CLAMP(b, -2e9, 2e9);
        #define ONE(x) (s[n - 1] = (x))
        #define TWO(x) (s[n - 2] = (x), n--)
        switch ((PsCode)o->op) {
        case PS_PUSH: s[n++] = o->v; break;
        case PS_JUMP: i = o->skip - 1; break;
        case PS_UNLESS: n--; if (a == 0) i = o->skip - 1; break;
        case PS_ABS: ONE(fabs(a)); break;
        case PS_NEG: ONE(-a); break;
        case PS_ADD: TWO(b + a); break;
        case PS_SUB: TWO(b - a); break;
        case PS_MUL: TWO(b * a); break;
        case PS_DIV: TWO(a != 0 ? b / a : 0); break;
        case PS_IDIV: TWO(ia ? (double)(ib / ia) : 0); break;
        case PS_MOD: TWO(ia ? (double)(ib % ia) : 0); break;
        case PS_AND: TWO((double)(ib & ia)); break;
        case PS_OR: TWO((double)(ib | ia)); break;
        case PS_XOR: TWO((double)(ib ^ ia)); break;
        case PS_NOT: ONE(a == 0 || a == 1 ? a == 0 : (double)~ia); break;
        case PS_BITSHIFT: TWO(ia >= 0 ? (double)(i32)((u32)ib << MIN(ia, 31)) : (double)((i32)ib >> MIN(-ia, 31))); break;
        case PS_ATAN: { double t = atan2(b, a) * 180 / M_PI; TWO(t < 0 ? t + 360 : t); break; }
        case PS_CEILING: ONE(ceil(a)); break;
        case PS_FLOOR: ONE(floor(a)); break;
        case PS_ROUND: ONE(floor(a + .5)); break;
        case PS_TRUNCATE: case PS_CVI: ONE(trunc(a)); break;
        case PS_CVR: break;
        case PS_COS: ONE(cos(a * M_PI / 180)); break;
        case PS_SIN: ONE(sin(a * M_PI / 180)); break;
        case PS_SQRT: ONE(a > 0 ? sqrt(a) : 0); break;
        case PS_LN: ONE(a > 0 ? log(a) : 0); break;
        case PS_LOG: ONE(a > 0 ? log10(a) : 0); break;
        case PS_EXP: { double t = pow(b, a); TWO(isfinite(t) ? t : 0); break; }
        case PS_EQ: TWO(b == a); break;
        case PS_NE: TWO(b != a); break;
        case PS_GT: TWO(b > a); break;
        case PS_GE: TWO(b >= a); break;
        case PS_LT: TWO(b < a); break;
        case PS_LE: TWO(b <= a); break;
        case PS_TRUE: s[n++] = 1; break;
        case PS_FALSE: s[n++] = 0; break;
        case PS_POP: n--; break;
        case PS_DUP: s[n++] = a; break;
        case PS_EXCH: s[n - 1] = b; s[n - 2] = a; break;
        case PS_INDEX: if (ia >= 0 && ia < n - 1) s[n - 1] = s[n - 2 - ia]; break;
        case PS_COPY: n--; if (ia > 0 && ia <= n && n + ia <= 100) { memcpy(s + n, s + n - ia, (size_t)ia * sizeof *s); n += (int)ia; } break;
        case PS_ROLL: {
            n -= 2;
            int c = (int)ib;
            if (c < 1 || c > n) break;
            double t[128];
            for (int k = 0; k < c; k++) t[((k + ia) % c + c) % c] = s[n - c + k];
            memcpy(s + n - c, t, (size_t)c * sizeof *s);
            break; }
        }
        #undef ONE
        #undef TWO
    }
    for (int i = 0; i < f->n; i++) out[i] = n - f->n + i >= 0 ? s[n - f->n + i] : 0;
    return f->n;
}
Fn *fn_open(Pdf *p, const Obj *o, int depth) {
    if (depth > 8 || ++p->functions > 20000) return NULL; // parts can be shared, and so multiply
    o = pdf_deref(p, o);
    Fn *f = arena_alloc(&p->mem, sizeof *f);
    if (o->kind == O_ARRAY) { // one function for each output
        f->type = -1;
        f->n = f->k = MIN(o->n, MANY);
        f->parts = arena_alloc(&p->mem, (size_t)f->k * sizeof *f->parts + 1);
        for (int i = 0; i < f->k; i++) if (!(f->parts[i] = fn_open(p, &o->v[i], depth + 1))) return NULL;
        return f->k ? f : NULL;
    }
    if (o->kind != O_DICT && o->kind != O_STREAM) return NULL;
    f->type = pdf_int(pdf_get(p, o, "FunctionType"), -9);
    f->m = pdf_nums(p, pdf_get(p, o, "Domain"), f->domain, 2 * MANY) / 2;
    int r = pdf_nums(p, pdf_get(p, o, "Range"), f->range, 2 * MANY) / 2;
    f->ranged = r > 0;
    f->n = r;
    if (f->m < 1) return NULL;
    if (f->type == 2) {
        const Obj *c0 = pdf_get(p, o, "C0"), *c1 = pdf_get(p, o, "C1");
        f->c1[0] = 1;
        f->n = MAX(1, pdf_nums(p, c0, f->c0, MANY));
        f->n = MAX(f->n, pdf_nums(p, c1, f->c1, MANY));
        f->power = pdf_num(pdf_get(p, o, "N"), 1);
        return f;
    }
    if (f->type == 3) {
        const Obj *parts = pdf_get(p, o, "Functions");
        f->k = parts->kind == O_ARRAY ? MIN(parts->n, 1000) : 0;
        if (!f->k) return NULL;
        f->parts = arena_alloc(&p->mem, (size_t)f->k * sizeof *f->parts);
        f->bounds = arena_alloc(&p->mem, (size_t)f->k * 3 * sizeof *f->bounds);
        for (int i = 0; i < f->k; i++) if (!(f->parts[i] = fn_open(p, &parts->v[i], depth + 1))) return NULL;
        for (int i = pdf_nums(p, pdf_get(p, o, "Bounds"), f->bounds, f->k - 1); i < f->k; i++) f->bounds[i] = f->domain[1];
        for (int i = 0; i < f->k; i++) f->bounds[f->k + 2 * i + 1] = 1;
        pdf_nums(p, pdf_get(p, o, "Encode"), f->bounds + f->k, 2 * f->k);
        f->n = f->parts[0]->n;
        return f;
    }
    if (o->kind != O_STREAM || !r) return NULL;
    Buf b = {0};
    pdf_stream(p, o, &b, NULL, NULL);
    if (f->type == 0) {
        double size[8];
        if (f->m > 8 || pdf_nums(p, pdf_get(p, o, "Size"), size, f->m) != f->m) { buf_free(&b); return NULL; }
        for (int i = 0; i < f->m; i++) { f->size[i] = (int)CLAMP(size[i], 1, 65536); f->encode[2 * i + 1] = f->size[i] - 1; }
        pdf_nums(p, pdf_get(p, o, "Encode"), f->encode, 2 * f->m);
        memcpy(f->decode, f->range, sizeof f->decode);
        pdf_nums(p, pdf_get(p, o, "Decode"), f->decode, 2 * f->n);
        f->bits = CLAMP(pdf_int(pdf_get(p, o, "BitsPerSample"), 8), 1, 32);
        f->samples = (const u8 *)arena_strndup(&p->mem, b.p ? b.p : "", b.n);
        f->bytes = b.n;
    } else if (f->type == 4) {
        PsOps ops = {0};
        Lex l = {(const u8 *)b.p, b.n, 0};
        Obj open = pdf_lex(p, &l, &p->mem, false, 0);
        if (!pdf_is(&open, "{") || !ps_block(p, &l, &ops, 0)) f = NULL;
        else {
            f->codes = ops.n;
            f->code = arena_alloc(&p->mem, (size_t)ops.n * sizeof *ops.v + 1);
            if (ops.n) memcpy(f->code, ops.v, (size_t)ops.n * sizeof *ops.v);
        }
        vec_free(&ops);
    } else f = NULL;
    buf_free(&b);
    return f;
}
static double sample_at(const Fn *f, u64 i) {
    u64 at = i * (u64)f->bits, v = 0;
    if ((at + (u64)f->bits + 7) / 8 > f->bytes) return 0;
    for (int k = 0; k < f->bits; ) {
        int have = 8 - (int)(at & 7), take = MIN(have, f->bits - k);
        v = v << take | (f->samples[at / 8] >> (have - take) & ((1u << take) - 1));
        at += (u64)take;
        k += take;
    }
    return (double)v / (double)((1ull << f->bits) - 1);
}
int fn_run(const Fn *f, const double *in, double *out) {
    if (!work(30 + 6 * f->codes + (f->type ? 0 : 12 * (i64)f->n << f->m))) { memset(out, 0, (size_t)f->n * sizeof *out); return f->n; }
    if (f->type == -1) {
        double v[MANY];
        for (int i = 0; i < f->k; i++) { fn_run(f->parts[i], in, v); out[i] = v[0]; }
        return f->k;
    }
    double x[MANY];
    for (int i = 0; i < f->m; i++) x[i] = MIN(MAX(in[i], f->domain[2 * i]), f->domain[2 * i + 1]);
    if (f->type == 2) {
        double t = f->power == 1 ? x[0] : pow(x[0], f->power);
        if (!isfinite(t)) t = 0;
        for (int i = 0; i < f->n; i++) out[i] = f->c0[i] + t * (f->c1[i] - f->c0[i]);
    } else if (f->type == 3) {
        int k = 0;
        while (k < f->k - 1 && x[0] >= f->bounds[k]) k++;
        double lo = k ? f->bounds[k - 1] : f->domain[0], hi = k < f->k - 1 ? f->bounds[k] : f->domain[1];
        const double *e = f->bounds + f->k + 2 * k;
        double t = hi > lo ? e[0] + (x[0] - lo) * (e[1] - e[0]) / (hi - lo) : e[0];
        fn_run(f->parts[k], &t, out);
    } else if (f->type == 4) ps_run(f, x, out);
    else { // samples, between the neighbours in every direction
        int lo[8];
        double part[8];
        for (int i = 0; i < f->m; i++) {
            double d = f->domain[2 * i + 1] - f->domain[2 * i], e = d > 0 ? f->encode[2 * i] + (x[i] - f->domain[2 * i]) * (f->encode[2 * i + 1] - f->encode[2 * i]) / d : 0;
            e = CLAMP(e, 0, f->size[i] - 1);
            lo[i] = MIN((int)e, MAX(0, f->size[i] - 2));
            part[i] = e - lo[i];
        }
        for (int j = 0; j < f->n; j++) out[j] = 0;
        for (int c = 0; c < 1 << f->m; c++) {
            double w = 1;
            u64 at = 0, step = 1;
            for (int i = 0; i < f->m; i++) {
                int up = c >> i & 1;
                w *= up ? part[i] : 1 - part[i];
                at += step * (u64)MIN(lo[i] + up, f->size[i] - 1);
                step *= (u64)f->size[i];
            }
            if (w > 0) for (int j = 0; j < f->n; j++) out[j] += w * sample_at(f, at * (u64)f->n + (u64)j);
        }
        for (int j = 0; j < f->n; j++) out[j] = f->decode[2 * j] + out[j] * (f->decode[2 * j + 1] - f->decode[2 * j]);
    }
    if (f->ranged) for (int j = 0; j < f->n; j++) out[j] = MIN(MAX(out[j], f->range[2 * j]), f->range[2 * j + 1]);
    return f->n;
}

// ── Colour spaces ───────────────────────────────────────────────
const ColorSpace CS_GRAY_ = {.kind = CS_GRAY, .n = 1}, CS_RGB_ = {.kind = CS_RGB, .n = 3}, CS_CMYK_ = {.kind = CS_CMYK, .n = 4};

const ColorSpace *cs_open(Pdf *p, const Obj *o, const Obj *res, int depth) {
    o = pdf_deref(p, o);
    if (depth > 8 || !work(100)) return &CS_GRAY_;
    if (o->kind == O_NAME) {
        if (!strcmp(o->s, "DeviceGray") || !strcmp(o->s, "G") || !strcmp(o->s, "CalGray")) return &CS_GRAY_;
        if (!strcmp(o->s, "DeviceRGB") || !strcmp(o->s, "RGB") || !strcmp(o->s, "CalRGB")) return &CS_RGB_;
        if (!strcmp(o->s, "DeviceCMYK") || !strcmp(o->s, "CMYK")) return &CS_CMYK_;
        if (!strcmp(o->s, "Pattern")) { static const ColorSpace pattern = {.kind = CS_PATTERN}; return &pattern; }
        const Obj *named = pdf_get(p, pdf_get(p, res, "ColorSpace"), o->s);
        return named->kind != O_NULL && !pdf_is(named, o->s) ? cs_open(p, named, res, depth + 1) : &CS_GRAY_;
    }
    if (o->kind != O_ARRAY || !o->n) return &CS_GRAY_;
    const Obj *kind = pdf_item(p, o, 0), *second = pdf_item(p, o, 1);
    if (o->n == 1 || pdf_is(kind, "CalGray") || pdf_is(kind, "CalRGB")) return cs_open(p, kind, res, depth + 1);
    ColorSpace *cs = arena_alloc(&p->mem, sizeof *cs);
    if (pdf_is(kind, "ICCBased")) {
        int n = pdf_int(pdf_get(p, second, "N"), 0);
        if (n == 1) return &CS_GRAY_;
        if (n == 4) return &CS_CMYK_;
        const ColorSpace *other = pdf_raw(second, "Alternate") ? cs_open(p, pdf_raw(second, "Alternate"), res, depth + 1) : NULL;
        return other && other->kind == CS_LAB ? other : &CS_RGB_;
    }
    if (pdf_is(kind, "Lab")) {
        *cs = (ColorSpace){.kind = CS_LAB, .n = 3, .white = {.9505, 1, 1.089}, .range = {-100, 100, -100, 100}};
        pdf_nums(p, pdf_get(p, second, "WhitePoint"), cs->white, 3);
        pdf_nums(p, pdf_get(p, second, "Range"), cs->range, 4);
        return cs;
    }
    if (pdf_is(kind, "Indexed") || pdf_is(kind, "I")) {
        const Obj *table = pdf_item(p, o, 3);
        *cs = (ColorSpace){.kind = CS_INDEXED, .n = 1, .base = cs_open(p, &o->v[1], res, depth + 1), .high = CLAMP(pdf_int(pdf_item(p, o, 2), 0), 0, 255)};
        if (table->kind == O_STR) cs->table = (const u8 *)table->s, cs->table_n = table->n;
        else if (table->kind == O_STREAM) {
            Buf b = {0};
            pdf_stream(p, table, &b, NULL, NULL);
            cs->table_n = (int)MIN(b.n, (size_t)65536);
            cs->table = (const u8 *)arena_strndup(&p->mem, b.p ? b.p : "", (size_t)cs->table_n);
            buf_free(&b);
        }
        if (cs->base->kind == CS_INDEXED || cs->base->kind == CS_PATTERN) cs->base = &CS_GRAY_;
        return cs;
    }
    if ((pdf_is(kind, "Separation") || pdf_is(kind, "DeviceN")) && o->n >= 4) {
        *cs = (ColorSpace){.kind = CS_TINT, .n = second->kind == O_ARRAY ? CLAMP(second->n, 1, MANY) : 1, .base = cs_open(p, &o->v[2], res, depth + 1), .fn = fn_open(p, &o->v[3], 0)};
        cs->none = pdf_is(second, "None");
        if (cs->base->kind == CS_INDEXED || cs->base->kind == CS_PATTERN) cs->base = &CS_GRAY_;
        return cs;
    }
    if (pdf_is(kind, "Pattern")) { *cs = (ColorSpace){.kind = CS_PATTERN, .base = cs_open(p, &o->v[1], res, depth + 1)}; return cs; }
    return &CS_GRAY_;
}
void cs_start(const ColorSpace *cs, double *v) {
    for (int i = 0; i < MANY; i++) v[i] = cs->kind == CS_TINT ? 1 : 0;
    if (cs->kind == CS_CMYK) v[3] = 1;
}
static u32 pack(double r, double g, double b) {
    return (u32)(CLAMP(r, 0, 1) * 255 + .5) << 16 | (u32)(CLAMP(g, 0, 1) * 255 + .5) << 8 | (u32)(CLAMP(b, 0, 1) * 255 + .5);
}
u32 cs_color(const ColorSpace *cs, const double *v) {
    switch (cs->kind) {
    case CS_GRAY: return pack(v[0], v[0], v[0]);
    case CS_RGB: return pack(v[0], v[1], v[2]);
    case CS_CMYK: {
        // What each full mix of the four inks looks like in offset print, and in between by how much of the paper each covers
        static const u8 inks[16][3] = {{255, 255, 255}, {35, 31, 32}, {255, 242, 0}, {28, 26, 0}, {236, 0, 140}, {36, 0, 0}, {237, 28, 36}, {34, 0, 0},
            {0, 173, 239}, {0, 15, 36}, {0, 166, 80}, {0, 19, 0}, {46, 49, 146}, {0, 0, 2}, {54, 54, 57}, {0, 0, 0}};
        double c[4], o[3] = {0};
        for (int i = 0; i < 4; i++) c[i] = CLAMP(v[i], 0, 1);
        for (int i = 0; i < 16; i++) {
            double w = 1;
            for (int k = 0; k < 4; k++) w *= i >> (3 - k) & 1 ? c[k] : 1 - c[k];
            for (int k = 0; k < 3; k++) o[k] += w * inks[i][k] / 255;
        }
        return pack(o[0], o[1], o[2]); }
    case CS_LAB: {
        double m = (v[0] + 16) / 116, l = m + CLAMP(v[1], cs->range[0], cs->range[1]) / 500, n = m - CLAMP(v[2], cs->range[2], cs->range[3]) / 200, x[3] = {l, m, n};
        for (int i = 0; i < 3; i++) x[i] = (x[i] >= 6.0 / 29 ? x[i] * x[i] * x[i] : 108.0 / 841 * (x[i] - 4.0 / 29)); // relative to white, so white stays white
        double lin[3] = {3.2406 * .9505 * x[0] - 1.5372 * x[1] - .4986 * 1.089 * x[2], -.9689 * .9505 * x[0] + 1.8758 * x[1] + .0415 * 1.089 * x[2], .0557 * .9505 * x[0] - .2040 * x[1] + 1.0570 * 1.089 * x[2]};
        for (int i = 0; i < 3; i++) lin[i] = lin[i] <= .0031308 ? 12.92 * lin[i] : 1.055 * pow(lin[i], 1 / 2.4) - .055;
        return pack(lin[0], lin[1], lin[2]); }
    case CS_INDEXED: {
        int i = CLAMP((int)v[0], 0, cs->high), n = cs->base->n;
        double c[MANY] = {0};
        for (int k = 0; k < n && i * n + k < cs->table_n; k++) {
            c[k] = cs->table[i * n + k] / 255.0;
            if (cs->base->kind == CS_LAB) c[k] = k ? cs->base->range[2 * k - 2] + c[k] * (cs->base->range[2 * k - 1] - cs->base->range[2 * k - 2]) : c[k] * 100;
        }
        return cs_color(cs->base, c); }
    case CS_TINT: {
        double c[MANY] = {0};
        if (cs->fn) fn_run(cs->fn, v, c);
        else return pack(1 - v[0], 1 - v[0], 1 - v[0]);
        return cs_color(cs->base, c); }
    case CS_PATTERN: break;
    }
    return 0;
}
