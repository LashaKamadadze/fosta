// The letter engine itself: bytes to a tree, to boxes, to what is painted. It reads what strangers wrote, so the program
// does not call it: it runs in the box (docs/sandbox.md). Everybody else uses html.h. Only src/html and its tests include this.
#pragma once
#include "html/html.h"

typedef struct Page Page;
// Here o->image may return a picture and set *pending as well: then it is only as large as the one that will come
Page *page_html(const char *html, size_t n, const DocOptions *o);
Page *page_text(const char *text, size_t n, bool flowed, const DocOptions *o);
void page_free(Page *d);
void page_set_options(Page *d, const DocOptions *o);
void page_images_changed(Page *d);
float page_layout(Page *d, float width, float zoom);
float page_width(Page *d);
void page_show(Page *d, float y0, float y1, Buf *out);   // what is painted between these heights, as doc_wire.c writes it
void page_places(Page *d, float y0, float y1, Buf *out); // where the pointer meets something there
void page_draw(Page *d, DrawList *dl, float x, float y, Rect visible); // both sides in one process, for tests
bool page_hit(Page *d, float x, float y, DocHit *out);
bool page_link(Page *d, int index, DocHit *out);
bool page_link_place(Page *d, int index, Rect *r);
int page_deceptive(Page *d, DocHit *first);
bool page_quote_button(Page *d, bool *folded, Rect *r);
void page_toggle_quote(Page *d);
bool page_has_quote(Page *d);
bool page_designed(Page *d);
bool page_paints_page(Page *d);
int page_blocked_images(Page *d);
int page_trackers(Page *d);
int page_tracker_urls(Page *d, const char **url, int max);
void page_select_start(Page *d, float x, float y, int clicks);
void page_select_to(Page *d, float x, float y);
void page_select_all(Page *d);
void page_select_clear(Page *d);
bool page_has_selection(Page *d);
void page_selection_text(Page *d, Buf *out);
void page_selection_html(Page *d, Buf *out);
void page_selection_clip(Page *d, Buf *out); // the letter's own pictures only by number: clip_pictures puts them in
int page_find(Page *d, const char *needle);
bool page_find_goto(Page *d, int index, Rect *where);
void page_plain(Page *d, Buf *out);
void page_sanitize(const char *html, size_t n, Buf *out);
void page_to_text(const char *html, size_t n, Buf *out);
