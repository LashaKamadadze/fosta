// The line format that iCalendar and vCard share (RFC 5545, 3.1; RFC 6350, 3.2).
#pragma once
#include "base/base.h"

typedef struct { char *name, *value; } LineParam;
typedef struct { char *group, *name, *value; Vec(LineParam) params; } CardLine; // names in capital letters, the value still escaped
typedef struct { const char *p, *end; } LineReader;

bool ics_line_next(LineReader *r, CardLine *l);     // frees what l held; at the end too
void ics_line_free(CardLine *l);
const char *ics_line_param(const CardLine *l, const char *name); // the first one, or NULL
bool ics_line_has_type(const CardLine *l, const char *type);     // TYPE=a,b;TYPE=c
char *ics_line_text(const char *value);             // without the backslashes; malloc'd
char *ics_line_piece(const char **s, char sep);     // up to the next unescaped sep, unescaped; NULL at the end
void ics_line_escape(const char *s, Buf *out);      // commas, semicolons, line ends
void ics_line_param_value(const char *s, Buf *out); // in quotes if it needs them
void ics_line_write(const char *s, size_t n, Buf *out); // folded, with CRLF
char *ics_file_text(const char *p, size_t n);       // a whole file as UTF-8 without NULs
