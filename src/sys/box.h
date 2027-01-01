// The box: a process of our own that has nothing to steal and may do nothing, in which foreign bytes are read
// (docs/sandbox.md). It is this same program, started again; box.c looks for that before main() runs, so a box works in
// every program that links sys/box.c and sys/box_lock.c, the tests too, and main() has nothing to do for it.
// What comes out of a box is as hostile as what went in: box.c vouches for lengths, never for contents.
#pragma once
#include "base/base.h"

typedef enum {
    BOX_LETTER, // letter_box(), for one conversation. All fonts are open in it
    BOX_PDF,    // pdf_box(), for one document. All fonts are open in it
    BOX_JOB,    // for one job. No file of any kind is open in it. Taken by box_job, like the next two
    BOX_SVG,    // likewise, for a picture with words in it: with the fonts for them
    BOX_TEXT,   // likewise, for files of letters and people: with the converters of libc for their character sets
    BOX_DATES,  // likewise, for calendars: with all time zones as well
    BOX_KINDS
} BoxKind;

// ── In the program ──────────────────────────────────────────────
// Any thread, but one thread at a time for each box.
typedef struct Box Box;
Box *box_take(BoxKind kind); // one that waited ready, or a new one. Never waits: where the process is still being started, what is sent lies ready for it,
                             // and if it cannot be, box_receive says that it is gone. NULL: no memory or no file descriptor left, so show nothing
bool box_none(void); // the last one could not be started: no process, no memory or no descriptor left. False again with the next that can. Cheap, any thread
void box_free(Box *b);       // kills it; it is never used for anything else. Does not wait. NULL is fine
// Whole messages, in both directions, any number under way. What they mean is between the two ends.
bool box_send(Box *b, const void *p, size_t n);       // never waits. false: gone, or it does not read what it got (256 MB, 250 messages): lost
bool box_send_parts(Box *b, const void *head, size_t hn, const void *p, size_t n); // the same, one message out of two pieces
int box_receive(Box *b, Buf *out, double seconds);    // 1: *out is the next one, copied into our memory. 0: none in this time. -1: gone. 0 seconds cost no system call
int box_fd(const Box *b);                             // for loop_watch(POLLIN): readable when something came or it died. box_receive empties it
void box_woken(Box *b);                               // the loop says that there is something: the next box_receive looks, however short ago it last did
double box_cpu(const Box *b);                         // processor seconds it has used since it was started
void box_allow_cpu(Box *b, double seconds);           // from now on; the kernel ends it when they are used up. 10 at the beginning

// "Run this function in a box on these bytes and give me the answer": a fresh box for every call.
// true: *out is what box_do_...() wrote. false: it died, took longer, wrote nothing, or *stop became true
// (looked at every few milliseconds; may be NULL). cpu: the processor seconds it took; may be NULL. It blocks: call it on a thread
typedef enum { JOB_IMAGE, JOB_SVG, JOB_MIME, JOB_ICS, JOB_VCARD, JOB_PASTE, JOB_HTML_CLEAN, JOB_HTML_TEXT, JOB_TABLE, JOB_CRL, JOB_OUTLOOK, JOB_KINDS } BoxJob;
bool box_job(BoxJob job, const void *p, size_t n, const bool *stop, double seconds, Buf *out, double *cpu);
// The same for a file that somebody chose: it may work for so many seconds, but on a busy machine that takes longer, and a good
// file is not refused for it (496): by the clock it gets at least BOX_PATIENCE
enum { BOX_PATIENCE = 15 };
bool box_work(BoxJob job, const void *p, size_t n, double seconds, Buf *out);

void box_warm(void);  // from main(): starts the ones that wait ready. Without it the first call does

// What holds, for Settings, Privacy: only what was really switched on by this kernel, as the last box that was ready said
typedef struct {
    bool known;     // false: no box has been ready yet
    bool files;     // it can open no file
    bool network;   // it can reach no network
    bool calls;     // the kernel ends it at the first system call that is not on the list
    bool self;      // the second layer, around the program itself: system calls it never needs
    bool fenced;    // and it writes nowhere but in its own folders, unless a person chose the place
    bool letters, pictures, pdf, mime, calendars, contacts, pasted; // what is read in a box at all, in this version
} BoxHolds;
BoxHolds box_holds(void); // cheap, any thread

// ── In the box ──────────────────────────────────────────────────
typedef struct BoxEnd BoxEnd;
bool box_read(BoxEnd *e, Buf *out);                   // waits for the next message; false: the program has gone, return
bool box_write(BoxEnd *e, const void *p, size_t n);   // waits for room; false likewise, or it is larger than 300 MB

// Written by whoever owns the part; weak, so that a program that links only some of them still links.
// Before the lock-down, while files can still be opened:
__attribute__((weak)) void font_box_init(void);  // for letters: the fonts of the interface (font/find.c)
__attribute__((weak)) void ofont_box_init(void); // for PDF and SVG: the fonts by their names (draw/image_font.c)
__attribute__((weak)) void pdf_box_init(void);   // for PDF: the character sets it borrows from libc
__attribute__((weak)) void charset_box_init(void); // the same for text (pim/charset.c)
__attribute__((weak)) void zone_box_init(void);  // for calendars (pim/zone.c)
// After it. There is no way to a file, a socket, another process or a second thread any more; whoever tries is killed
__attribute__((weak)) void letter_box(BoxEnd *e);
__attribute__((weak)) void pdf_box(BoxEnd *e);
__attribute__((weak)) void box_do_image(const u8 *p, size_t n, Buf *out);
__attribute__((weak)) void box_do_mime(const u8 *p, size_t n, Buf *out);
__attribute__((weak)) void box_do_ics(const u8 *p, size_t n, Buf *out);
__attribute__((weak)) void vcard_box(BoxEnd *e, const u8 *p, size_t n); // JOB_VCARD: answers in several messages, so it is not for box_job
__attribute__((weak)) void box_do_table(const u8 *p, size_t n, Buf *out); // contacts as .csv or .ldif
__attribute__((weak)) void box_do_outlook(const u8 *p, size_t n, Buf *out); // winmail.dat and .msg (pim/outlook.c)
__attribute__((weak)) void box_do_crl(const u8 *p, size_t n, Buf *out); // a list of withdrawn certificates (pim/smime_crl.c)
__attribute__((weak)) void box_do_paste(const u8 *p, size_t n, Buf *out);
__attribute__((weak)) void box_do_html_clean(const u8 *p, size_t n, Buf *out);
__attribute__((weak)) void box_do_html_text(const u8 *p, size_t n, Buf *out);
