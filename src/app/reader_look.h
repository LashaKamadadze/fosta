// How a sender looks, for all views: the letter, the list, notifications.
#pragma once
#include "app/app.h"

bool letter_forged(const Email *e);           // the checks say that it does not come from whom it names
bool file_known_sealed(int email, const Attachment *a); // it is a letter that was encrypted, which its name does not say; known once it was read for something (352)
const char *answer_words(const Email *e, const Addrs *to, const Addrs *cc, const Addrs *bcc, char out[400]); // whom an answer goes to
const char *sender_name(const Email *e);       // as in the contacts, unless it is forged: then only what it says itself
void letter_stamp(UI *ui, Rect r, const Email *e, float cancel); // the sender's stamp, or its empty place where a stamp would vouch for a forger
// An address, or the name of a host, that is too long for w loses its middle: who it really is stands at the end
const char *address_fit(UI *ui, TextStyle st, const char *s, float w);
const char *name_fit(UI *ui, TextStyle st, const char *name, float w); // the same where an address stands for a name
