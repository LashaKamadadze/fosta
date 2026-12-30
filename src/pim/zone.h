// Time zones, shared inside src/pim.
#pragma once
#include "pim/pim.h"

typedef struct Zone Zone;
const Zone *zone_find(const char *name);      // NULL or "": the local one; NULL if there is no such zone. Lives forever
const char *zone_name_of(const char *name);   // the IANA name for a Windows name, a vendor's path or an IANA name; NULL if unknown
int zone_offset(const Zone *z, i64 t, bool *dst, const char **abbr); // seconds east of UTC
bool zone_change(const Zone *z, i64 after, i64 *at); // the next change of its offset
i64 zone_wall(const Zone *z, i64 wall);       // wall clock seconds (as if UTC) to UTC
const char *zone_like(const Zone *z, i64 around); // a well-known zone whose clocks do the same in these years, or NULL
void zone_vtimezone(const Zone *z, const char *tzid, i64 from, Buf *out);
