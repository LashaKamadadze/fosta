// Time zones, shared inside src/pim.
#pragma once
#include "pim/pim.h"

typedef struct Zone Zone;
const Zone *zone_find(const char *name);      // NULL or "": the local one; NULL if there is no such zone. Lives forever
const char *zone_name_of(const char *name);   // the IANA name for a Windows name, a vendor's path or an IANA name, and the nearest one for a mere offset; NULL if unknown
const char *zone_name_sure(const char *name); // the same, but NULL where only an offset is understood: whoever knows its rules knows better
int zone_offset(const Zone *z, i64 t, bool *dst, const char **abbr); // seconds east of UTC
bool zone_change(const Zone *z, i64 after, i64 *at); // the next change of its offset
i64 zone_wall(const Zone *z, i64 wall);       // wall clock seconds (as if UTC) to UTC
typedef struct { i64 at; int off; } ZoneStep; // from then on; the first one: since ever
const char *zone_like(const char *text, const ZoneStep *s, int n, i64 from, i64 to); // the zone whose clocks do the same between the two, if possible one that the text names; NULL: none
const char *zone_fixed(int off);              // one that always has this offset; "UTC" if there is none
void zone_vtimezone(const Zone *z, const char *tzid, i64 from, Buf *out);
