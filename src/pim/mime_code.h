// Shared inside src/pim: transfer encodings and header fields.
#pragma once
#include "pim/pim.h"

void mime_b64_loose(const char *p, size_t n, Buf *out);   // decodes what it can, stops after the end mark if text follows
bool mime_b64_plausible(const char *p, size_t n);         // is this base64 at all?
void mime_qp_loose(const char *p, size_t n, Buf *out);
void mime_uu_loose(const char *p, size_t n, Buf *out);
void mime_b64_lines(const void *p, size_t n, const char *eol, Buf *out); // 76 to a line
void mime_qp_lines(const char *p, size_t n, Buf *out);    // text with \n or \r\n; lines at most 76, CRLF
void mime_join_delsp(Buf *t);             // format=flowed; delsp=yes: what is left is flowed as any other
char *mime_unflow(const char *text);      // format=flowed to plain lines, as they were written; malloc'd

// For the two ends of a box (box_text.c): what a node owns besides its fields, a node made of such, and the letter's own copy
const char *mime_own(const Mime *m, size_t *n);
Mime *mime_new(char *own, size_t n); // takes own over
char *mime_old_lines(const char *p, size_t n); // a copy, with the line ends of an old Mac made ours
#define MIME_FLAGS (F_SEEN | F_STAR | F_ANSWERED | F_ATTACH | F_INVITE | F_OPAQUE | F_IMPORTANT | F_SIGNED | F_ENCRYPTED | F_MDN_ASKED | F_BULK | F_NOTICE) // all that mime_to_email ever sets

void mime_words(const char *s, size_t n, Buf *out); // RFC 2047, raw 8-bit bytes made UTF-8, one line without control characters
char *mime_param(const char *value, const char *name); // of a structured field; RFC 2231 joined and decoded; NULL if absent
void mime_addrs(const char *raw, Addrs *out);  // appends
void mime_clean(const char *s, Buf *out);            // control characters out, so that nothing can start a new line
const char *mime_type_of(const char *file);            // by its ending, or NULL
const char *mime_ending_of(const char *type);          // ".pdf", or ""
void mime_field_drop(Buf *headers, const char *field); // with the lines that go on with it
char *mime_wire_address(const char *email);            // as it stands in a header: another alphabet in the domain becomes xn--…; malloc'd
