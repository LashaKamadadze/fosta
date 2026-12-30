// uses: app/[a-l]*.c app/[n-o]*.c app/palette.c app/prefs.c app/prefs_[aklrs]*.c app/prefs_pgp.c app/preview.c app/print.c app/[r-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// The page Privacy promises no more than holds (docs/sandbox.md, rule 6): every combination of what the box can and cannot do.
#include "app/prefs_privacy.c"

static int bad;
#define CHECK(c) do { if (!(c)) bad++, printf("%s:%d: %s\n  with %03x: %s\n", __FILE__, __LINE__, #c, bits, words ? words : "nothing"); } while (0)

int main(void) {
    Arena a = {0};
    strcpy(cfg.language, "en");
    for (int bits = 0; bits < 1 << 13; bits++) {
        bool on[13];
        for (int i = 0; i < 13; i++) on[i] = bits >> i & 1;
        const BoxHolds h = {.known = on[0], .files = on[1], .network = on[2], .calls = on[3], .self = on[4], .letters = on[5], .pictures = on[6], .pdf = on[7],
                            .mime = on[8], .calendars = on[9], .contacts = on[10], .pasted = on[11], .fenced = on[12]};
        const char *words = box_words(&a, &h), *more = box_more(&a, &h);
        const bool any = h.letters || h.pictures || h.pdf, shut = h.known && any;
#define SAYS(s) (strstr(words, s) != NULL)
#define MORE(s) (strstr(more, s) != NULL)
        // Am I protected: only from what is read apart, and only as far as this system goes. Nothing is promised before a box was ready
        CHECK(SAYS("contents of letters") == h.letters && SAYS("pictures") == h.pictures && SAYS("PDF files") == h.pdf && SAYS("separate room") == any);
        CHECK(SAYS("stays locked in there: it can reach neither your files nor the internet") == (shut && h.files && h.network));
        CHECK(SAYS("cannot reach your files") == (shut && h.files && !h.network) && SAYS("cannot keep it from the internet") == (shut && h.files && !h.network));
        CHECK(SAYS("cannot reach the internet") == (shut && h.network && !h.files) && SAYS("cannot keep it from your files") == (shut && h.network && !h.files));
        CHECK(SAYS("cannot lock that room") == (shut && !h.files && !h.network));
        CHECK(SAYS("harmful") == shut);
        CHECK(SAYS("Nothing here protects you from a letter that lies to you")); // what is not covered, always
        // The details
        CHECK(MORE("calendar files") == h.calendars && MORE("contact files") == h.contacts && MORE("what you paste") == h.pasted);
        CHECK(MORE("in such a room as well") == (h.calendars || h.contacts || h.pasted));
        CHECK(MORE("The system ends it") == (h.known && h.calls && (h.files || h.network)));
        CHECK(MORE("opened outside of it, beside your keys"));
        CHECK(MORE("Fosta itself gives up") == h.self && MORE("only in its own folders") == h.fenced && MORE("a fence and not a wall") == (h.self || h.fenced));
        CHECK(!SAYS("  ") && !SAYS(", .") && str_ends(words, ".") && !MORE("  ") && !MORE("\n\n") && *more != '\n' && str_ends(more, "."));
        if (bad > 5) break;
    }
    arena_free(&a);
    if (!bad) puts("ok");
    return bad != 0;
}
