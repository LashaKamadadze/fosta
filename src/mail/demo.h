// How the demo's letters are put together: conv() opens a conversation, each
// mail() adds a letter to it, and what follows changes that letter.
#pragma once
#include "mail/model.h"
typedef struct { const char *name, *email; } Who;
extern const Who ME, WORK;
void conv(int account, const char *box, const char *subject);
Email *mail(Who from, i64 date, const char *text);     // paragraphs; "- " makes a list; from ME or WORK: into Sent
Email *page(Who from, i64 date, char *html, const char *preview); // a designed letter; takes html
void unread(void);
void plain(void);                                      // the letters that follow are text/plain
void no_quote(void);                                   // the next answer does not quote
void to(Who who);
void cc(Who who);
void label(const char *name);
void mark(u32 flags);
void into(const char *box);
void attach(const char *name, const char *type, MakeFn fn, int arg, u64 size);
void attach_text(const char *name, const char *type, const char *text);
void inline_picture(const char *cid, MakeFn fn, int arg, u64 size, int w, int h);
void newsletter(const char *list_id);
void forged(void);                                     // fails the checks of where it comes from
void conv_end(void);
const char *T(const char *fmt, ...) PRINTF(1, 2);      // lives as long as the filling
const char *day_en(int days);                          // "Saturday 2 January"
const char *day_ka(int days);                          // "შაბათს, 2 იანვარს"
int workday(int days);                                 // that day, or the Monday after it
enum { TODAY = 420 };                                  // minutes that the letters of today reach back: the first arguments of ago() are below
i64 ago(int minutes);                                  // at most TODAY; always today, and always in the same order
void demo_pages(void);                                 // demopages.c: designed letters, services, the studio
