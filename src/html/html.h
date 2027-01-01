// Letters: HTML and plain text, laid out and drawn. Nothing here runs scripts,
// opens files or goes to the network: pictures arrive only through the callback.
#pragma once
#include "base/base.h"
#include "draw/draw.h"

typedef struct Doc Doc;
typedef struct DocBox DocBox;
typedef struct { // what is known of a picture that is still coming: its size, or the first bytes of its file, which are read in the box
    int w, h;
    const void *p;
    size_t n;
    int most;           // it will be made smaller to fit into this square; 0: not
} DocBegin;
typedef struct {
    // Asked for each picture. Return it, or NULL and set *pending (coming, call
    // doc_images_changed later) or *blocked (remote, not allowed).
    const Image *(*image)(const char *url, bool *pending, bool *blocked, void *user);
    void (*begin)(const char *url, DocBegin *b, void *user); // asked for each that is pending, so that its place is kept free; may be NULL
    int (*frame)(const Image *im, void *user); // asked while drawing, for each picture with several frames that is in view: the one to show; NULL: the first
    void *user;
    bool dark;          // recolour a light letter for a dark sheet
    bool keep_colors;   // but not this one
    Color text, link, quote, sheet, select, find;
    TextStyle body;     // the reader's own font, for text and unstyled HTML
    bool clean_links;   // drop tracking parameters
    DocBox *box;        // where it is read, together with others; NULL: in one of its own. Counts when the Doc is made
    void (*news)(void *user); // called in the loop when there is something else to draw: what doc_waits stood for is there, a selection came late, or the Doc is lost
} DocOptions;

// Letters are read in a process of their own (docs/sandbox.md): one for each conversation, which shares nothing with others
DocBox *doc_box_new(void);        // the process comes with the first Doc
void doc_box_free(DocBox *b);     // its Docs are lost, but still have to be freed

Doc *doc_html(const char *html, size_t n, const DocOptions *o);
Doc *doc_text(const char *text, size_t n, bool flowed, const DocOptions *o); // links, quotes, signature, emoji
Doc *doc_lines(const char *text, size_t n, const DocOptions *o); // the source of a letter, a file: every line as it is (1045)
void doc_free(Doc *d);
bool doc_lost(Doc *d);    // its box died, hung or talked nonsense: from now on the Doc is empty and every call harmless. What it says about links and trackers means nothing then
// A call that needs the box waits a tenth of a second at most, all of them together. What is not answered by then is given back empty (0, false,
// nothing written) and doc_waits is true until `news`: then ask again, and it is there. While a letter is laid out anew the one before is
// still here, with its height, and is painted. After some seconds without an answer the letter is lost
bool doc_waits(Doc *d);
double doc_patience(double seconds); // how long one question may hold the window from now on; what it was before. For who asks hundreds of letters in turn
bool doc_lost_by(Doc *d); // and it was this one that was being read
void doc_set_options(Doc *d, const DocOptions *o);
void doc_images_changed(Doc *d);
float doc_layout(Doc *d, float width, float zoom); // returns the height; cheap when nothing changed
float doc_width(Doc *d);                            // may be wider than asked: then scroll sideways or shrink
void doc_draw(Doc *d, DrawList *dl, float x, float y, Rect visible);

typedef struct {
    const char *href, *text;   // href cleaned, if asked to
    const char *raw_href;
    bool deceptive;            // the text names another site than the link
    const char *image_src, *alt;
    bool quote_toggle;         // the "…" that unfolds quoted text
    Rect r;
} DocHit;
bool doc_hit(Doc *d, float x, float y, DocHit *out); // relative to the letter
bool doc_link(Doc *d, int index, DocHit *out);       // the links in reading order; false after the last one
bool doc_link_place(Doc *d, int index, Rect *r);     // only where it stands: cheap enough for every one in every frame
int doc_deceptive(Doc *d, DocHit *first);            // how many links lie about where they go, and the first of them
bool doc_quote_button(Doc *d, bool *folded, Rect *r); // where the "…" stands; false without one
void doc_toggle_quote(Doc *d);                       // quoted history, folded at first
bool doc_has_quote(Doc *d);
bool doc_designed(Doc *d);                           // laid out by its sender, not typed by a person
bool doc_paints_page(Doc *d);                        // and it colours all the ground it stands on
int doc_blocked_images(Doc *d);
int doc_trackers(Doc *d);                            // 1x1 and known tracking pictures, never loaded
int doc_tracker_urls(Doc *d, const char **url, int max); // their addresses
// Selection by point; double and triple clicks take words and paragraphs
void doc_select_start(Doc *d, float x, float y, int clicks);
void doc_select_to(Doc *d, float x, float y);
void doc_select_all(Doc *d);
void doc_select_clear(Doc *d);
bool doc_has_selection(Doc *d);
void doc_selection_text(Doc *d, Buf *out);
void doc_selection_html(Doc *d, Buf *out);
void doc_selection_clip(Doc *d, Buf *out);           // the same for other programs: the letter's own pictures (cid:) are in it
int doc_find(Doc *d, const char *needle);            // marks all, returns how many
bool doc_find_goto(Doc *d, int index, Rect *where);
void doc_plain(Doc *d, Buf *out);
// HTML that is safe to quote in an answer: no scripts, styles kept inline, remote pictures as they were
// Both from any thread, each in a new box: a millisecond or two, so not many in a frame. True, and nothing written: there was
// nothing in it. False: the box was lost, nobody knows what is in it, and nothing was written
bool html_sanitize(const char *html, size_t n, Buf *out);
bool html_to_text(const char *html, size_t n, Buf *out);
void html_escape(Buf *out, const char *s, int n);
bool link_clean(const char *url, Buf *out); // true if something was removed
