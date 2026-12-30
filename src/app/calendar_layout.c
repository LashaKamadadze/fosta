// Who sits next to whom: overlapping events side by side, long ones in rows.
#include "app/calendar.h"

int snap(int minute, int step) {
    int half = minute >= 0 ? step / 2 : -(step / 2);
    return (minute + half) / step * step;
}

static int slot_cmp(const void *a, const void *b) {
    const Slot *x = a, *y = b;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    if (x->to != y->to) return x->to > y->to ? -1 : 1; // the longer one first, on the left
    return (x->tag > y->tag) - (x->tag < y->tag);
}
static int slot_end(const Slot *s, int min_len) { return MAX(s->to, s->from + min_len); }

// One group of events that hang together: s[0..n)
static void group_layout(Slot *s, int n, int cols, int min_len) {
    for (int i = 0; i < n; i++) {
        // Grow to the right as far as no neighbour is in the way
        s[i].cols = cols;
        s[i].span = 1;
        for (int c = s[i].col + 1; c < cols; c++) {
            bool blocked = false;
            for (int k = 0; k < n && !blocked; k++)
                blocked = s[k].col == c && s[k].from < slot_end(&s[i], min_len) && slot_end(&s[k], min_len) > s[i].from;
            if (blocked) break;
            s[i].span++;
        }
    }
}
void slots_layout(Slot *s, int n, int min_len) {
    enum { MAX_COLS = 64 };
    int ends[MAX_COLS], cols = 0, group = 0, group_end = INT32_MIN;
    if (n > 0) qsort(s, (size_t)n, sizeof *s, slot_cmp);
    for (int i = 0; i < n; i++) {
        if (s[i].from >= group_end) {
            group_layout(s + group, i - group, cols, min_len);
            group = i;
            cols = 0;
        }
        int c = 0;
        while (c < cols && ends[c] > s[i].from) c++;
        if (c == MAX_COLS) c = MAX_COLS - 1; // more than anyone can see
        if (c >= cols) cols = c + 1;
        ends[c] = slot_end(&s[i], min_len);
        s[i].col = c;
        group_end = MAX(group_end, ends[c]);
    }
    group_layout(s + group, n - group, cols, min_len);
}

static int bar_cmp(const void *a, const void *b) {
    const Bar *x = a, *y = b;
    if (x->first != y->first) return x->first < y->first ? -1 : 1;
    if (x->last != y->last) return x->last > y->last ? -1 : 1;
    return (x->tag > y->tag) - (x->tag < y->tag);
}
int bars_layout(Bar *b, int n) {
    int rows = 0;
    if (n > 0) qsort(b, (size_t)n, sizeof *b, bar_cmp);
    for (int i = 0; i < n; i++) {
        int row = 0;
        for (int k = 0; k < i; k++) // sorted, so restarting after a hit is enough
            if (b[k].row == row && b[k].last >= b[i].first) row++, k = -1;
        b[i].row = row;
        rows = MAX(rows, row + 1);
    }
    return rows;
}
