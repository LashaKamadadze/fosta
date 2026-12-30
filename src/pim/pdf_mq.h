// The arithmetic decoder that JBIG2 and JPEG 2000 share (T.88 annex E, T.800 annex C).
#pragma once
#include "base/base.h"

typedef struct { const u8 *p, *end; u32 c, a; int ct; } Mq;
static const struct { u16 qe; u8 mps, lps, turn; } MQ_STATES[47] = { // how likely the rarer bit is, and where to go after either
    {0x5601, 1, 1, 1}, {0x3401, 2, 6, 0}, {0x1801, 3, 9, 0}, {0x0AC1, 4, 12, 0}, {0x0521, 5, 29, 0}, {0x0221, 38, 33, 0}, {0x5601, 7, 6, 1},
    {0x5401, 8, 14, 0}, {0x4801, 9, 14, 0}, {0x3801, 10, 14, 0}, {0x3001, 11, 17, 0}, {0x2401, 12, 18, 0}, {0x1C01, 13, 20, 0}, {0x1601, 29, 21, 0},
    {0x5601, 15, 14, 1}, {0x5401, 16, 14, 0}, {0x5101, 17, 15, 0}, {0x4801, 18, 16, 0}, {0x3801, 19, 17, 0}, {0x3401, 20, 18, 0}, {0x3001, 21, 19, 0},
    {0x2801, 22, 19, 0}, {0x2401, 23, 20, 0}, {0x2201, 24, 21, 0}, {0x1C01, 25, 22, 0}, {0x1801, 26, 23, 0}, {0x1601, 27, 24, 0}, {0x1401, 28, 25, 0},
    {0x1201, 29, 26, 0}, {0x1101, 30, 27, 0}, {0x0AC1, 31, 28, 0}, {0x09C1, 32, 29, 0}, {0x08A1, 33, 30, 0}, {0x0521, 34, 31, 0}, {0x0441, 35, 32, 0},
    {0x02A1, 36, 33, 0}, {0x0221, 37, 34, 0}, {0x0141, 38, 35, 0}, {0x0111, 39, 36, 0}, {0x0085, 40, 37, 0}, {0x0049, 41, 38, 0}, {0x0025, 42, 39, 0},
    {0x0015, 43, 40, 0}, {0x0009, 44, 41, 0}, {0x0005, 45, 42, 0}, {0x0001, 45, 43, 0}, {0x5601, 46, 46, 0}};

static inline void mq_byte(Mq *m) { // after the end come ones, as the standards want it
    u32 now = m->p < m->end ? *m->p : 0xFF, next = m->p + 1 < m->end ? m->p[1] : 0xFF;
    if (now == 0xFF && next > 0x8F) { m->c += 0xFF00; m->ct = 8; return; }
    if (m->p < m->end) m->p++;
    m->c += next << (now == 0xFF ? 9 : 8);
    m->ct = now == 0xFF ? 7 : 8;
}
static inline Mq mq_new(const u8 *p, size_t n) {
    Mq m = {.p = p, .end = p + n, .a = 0x8000};
    m.c = (n ? *p : 0xFFu) << 16;
    mq_byte(&m);
    m.c <<= 7;
    m.ct -= 7;
    return m;
}
static inline int mq_bit(Mq *m, u8 *cx) { // a context: state << 1 | the likelier bit
    int i = *cx >> 1, bit = *cx & 1;
    u32 qe = MQ_STATES[i].qe;
    m->a -= qe;
    bool rare;
    if (m->c >> 16 < qe) {
        rare = m->a >= qe;
        m->a = qe;
    } else {
        m->c -= qe << 16;
        if (m->a & 0x8000) return bit;
        rare = m->a < qe;
    }
    if (rare) {
        *cx = (u8)(MQ_STATES[i].lps << 1 | (bit ^ MQ_STATES[i].turn));
        bit ^= 1;
    } else *cx = (u8)(MQ_STATES[i].mps << 1 | bit);
    do {
        if (!m->ct) mq_byte(m);
        m->a <<= 1;
        m->c <<= 1;
        m->ct--;
    } while (!(m->a & 0x8000));
    return bit;
}
