// A card as a server has it, with everything that RFC 9553 knows, and whether two of them say the same.
#pragma once
#include "base/json.h"
static bool server_only(const char *key) { static const char *const list[] = {"id", "blobId", "addressBookIds", "myRights", "updated", "uid", "members", "version"}; for (int i = 0; i < COUNT(list); i++) if (str_eq(list[i], key)) return true; return false; }
static bool as_said(const Json *a, const Json *b, int deep, Buf *why) { // field by field. What does not count: the names of the types, null, what only the server knows
    if (!a || !b || a->type != b->type) return false;
    if (a->type == J_STR) return !strcmp(a->str, b->str);
    if (a->type == J_NUM) return a->num == b->num;
    if (a->type == J_BOOL) return a->b == b->b;
    const Json *x = a->child, *y = b->child;
    if (a->type == J_ARR) { while (x && y && as_said(x, y, deep + 1, why)) x = x->next, y = y->next; return !x && !y; }
    for (int pass = 0; pass < 2; pass++) for (x = (pass ? b : a)->child, y = pass ? a : b; x; x = x->next) {
        if (str_eq(x->key, "@type") || x->type == J_NULL || (!deep && server_only(x->key))) continue;
        if (as_said(x, json_get(y, x->key), deep + 1, why)) continue;
        if (!why->n) { buf_fmt(why, "%s: ", x->key); json_write(x, why); buf_str(why, " / "); json_write(json_get(y, x->key), why); }
        return false;
    }
    return true;
}
static const char WHOLE_CARD[] = "{\"@type\":\"Card\",\"version\":\"1.0\",\"id\":\"c7\",\"addressBookIds\":{\"b1\":true},\"uid\":\"urn:uuid:03a0e51f-d1aa-4385-8a53-e29025acd8af\",\"kind\":\"individual\",\"language\":\"ka\",\"created\":\"2022-09-30T14:35:10Z\",\"updated\":\"2025-01-02T03:04:05Z\",\"prodId\":\"Some, Book; 1.0\","
    "\"name\":{\"full\":\"Dr. Nino Maria Beridze\",\"components\":[{\"kind\":\"title\",\"value\":\"Dr.\"},{\"kind\":\"given\",\"value\":\"Nino\",\"phonetic\":\"nee-no\"},{\"kind\":\"given2\",\"value\":\"Maria\"},{\"kind\":\"surname\",\"value\":\"Beridze\"}],\"isOrdered\":true,\"sortAs\":{\"surname\":\"Beridze\"}},"
    "\"nicknames\":{\"k1\":{\"@type\":\"Nickname\",\"name\":\"Nini\",\"contexts\":{\"private\":true},\"pref\":2},\"k2\":{\"name\":\"Nina\"}},"
    "\"organizations\":{\"o1\":{\"@type\":\"Organization\",\"name\":\"Post, Ltd; Tbilisi\",\"units\":[{\"name\":\"Letters\"},{\"name\":\"Stamps\",\"sortAs\":\"st\"}],\"sortAs\":\"Post\"},\"o2\":{\"name\":\"Choir\",\"contexts\":{\"private\":true}},\"o3\":{\"units\":[{\"name\":\"Only a department\"}]}},"
    "\"titles\":{\"t1\":{\"kind\":\"title\",\"name\":\"Director\",\"organizationId\":\"o1\"},\"t2\":{\"kind\":\"role\",\"name\":\"Singer\",\"organizationId\":\"o2\"}},"
    "\"emails\":{\"e1\":{\"@type\":\"EmailAddress\",\"address\":\"home@x.example\",\"contexts\":{\"private\":true},\"pref\":1},\"e2\":{\"address\":\"work@x.example\",\"contexts\":{\"work\":true,\"example.com:odd\":true},\"label\":\"Boat, blue\"}},"
    "\"phones\":{\"p1\":{\"number\":\"tel:+995-599-12-34-56\",\"features\":{\"mobile\":true,\"text\":true},\"pref\":1},\"p2\":{\"number\":\"+995 32 2 00 00 00;ext=5\",\"features\":{\"fax\":true},\"contexts\":{\"work\":true},\"label\":\"კარი\"}},"
    "\"onlineServices\":{\"s1\":{\"service\":\"Mastodon\",\"user\":\"@nini@x.example\",\"uri\":\"https://x.example/@nini\"},\"s2\":{\"uri\":\"xmpp:nini@x.example\",\"label\":\"chat\"},\"s3\":{\"service\":\"Game\",\"user\":\"nini77\"},\"s4\":{\"uri\":\"https://y.example/?a=1,2;b\"}},"
    "\"preferredLanguages\":{\"l1\":{\"language\":\"ka\",\"pref\":1,\"contexts\":{\"private\":true}},\"l2\":{\"language\":\"fr\"}},\"calendars\":{\"c1\":{\"kind\":\"calendar\",\"uri\":\"webcal://x.example/c.ics\"},\"c2\":{\"kind\":\"freeBusy\",\"uri\":\"https://x.example/fb\",\"mediaType\":\"text/calendar\"}},"
    "\"schedulingAddresses\":{\"sched1\":{\"uri\":\"mailto:nini@x.example\"}},\"cryptoKeys\":{\"k1\":{\"uri\":\"data:application/pgp-keys;base64,LS0tLS1CRUdJTg==\",\"mediaType\":\"application/pgp-keys\"}},\"directories\":{\"d1\":{\"kind\":\"entry\",\"uri\":\"https://x.example/nini.vcf\"},\"d2\":{\"kind\":\"directory\",\"uri\":\"ldap://x.example/o=Post,c=GE\",\"listAs\":2}},"
    "\"links\":{\"l1\":{\"uri\":\"https://x.example/a;b,c\",\"label\":\"Blog\"},\"l2\":{\"kind\":\"contact\",\"uri\":\"mailto:info@x.example\",\"pref\":1}},\"media\":{\"m1\":{\"kind\":\"logo\",\"uri\":\"https://x.example/logo.png\",\"mediaType\":\"image/png\"},\"m2\":{\"kind\":\"sound\",\"uri\":\"data:audio/ogg;base64,T2dn\"}},"
    "\"addresses\":{\"a1\":{\"components\":[{\"kind\":\"number\",\"value\":\"12\"},{\"kind\":\"separator\",\"value\":\" \"},{\"kind\":\"name\",\"value\":\"Rustaveli Ave\"},{\"kind\":\"apartment\",\"value\":\"3\"},{\"kind\":\"locality\",\"value\":\"Tbilisi\"},{\"kind\":\"postcode\",\"value\":\"0108\"},{\"kind\":\"country\",\"value\":\"Georgia\"}],\"countryCode\":\"GE\",\"coordinates\":\"geo:41.7,44.8\",\"timeZone\":\"Asia/Tbilisi\",\"full\":\"12 Rustaveli \\\"Ave\\\"\\nTbilisi 0108\",\"isOrdered\":true,\"contexts\":{\"private\":true,\"delivery\":true},\"pref\":1},"
        "\"a2\":{\"full\":\"Somewhere 5\\nUpstairs, left\",\"contexts\":{\"work\":true}},\"a3\":{\"components\":[{\"kind\":\"locality\",\"value\":\"Batumi\"},{\"kind\":\"country\",\"value\":\"Georgia\"}]}},"
    "\"anniversaries\":{\"b1\":{\"kind\":\"birth\",\"date\":{\"@type\":\"PartialDate\",\"year\":1990,\"month\":5,\"day\":24},\"place\":{\"full\":\"Kutaisi\"}},\"w1\":{\"kind\":\"wedding\",\"date\":{\"month\":6,\"day\":7},\"label\":\"Ours\"},\"d1\":{\"kind\":\"death\",\"date\":{\"@type\":\"Timestamp\",\"utc\":\"2019-10-15T23:10:00Z\"}},\"w2\":{\"kind\":\"wedding\",\"date\":{\"year\":1985}}},"
    "\"relatedTo\":{\"urn:uuid:f81d4fae-7dec-11d0-a765-00a0c91e6bf6\":{\"@type\":\"Relation\",\"relation\":{\"spouse\":true,\"friend\":true}},\"Luka, the boy; 7\":{\"relation\":{\"child\":true}},\"nobody\":{\"relation\":{}}},"
    "\"personalInfo\":{\"i1\":{\"kind\":\"expertise\",\"value\":\"stamps\",\"level\":\"high\",\"listAs\":1},\"i2\":{\"kind\":\"hobby\",\"value\":\"reading\",\"level\":\"low\"},\"i3\":{\"kind\":\"interest\",\"value\":\"r&b music\",\"label\":\"on Fridays\"}},"
    "\"speakToAs\":{\"grammaticalGender\":\"feminine\",\"pronouns\":{\"q1\":{\"pronouns\":\"she/her\",\"pref\":1}}},\"keywords\":{\"favorite\":true,\"old, friends\":true,\"kiln\":true},"
    "\"notes\":{\"n1\":{\"note\":\"one\\ntwo, three;\",\"created\":\"2022-11-23T15:01:32Z\",\"author\":{\"name\":\"Ana\"}},\"n2\":{\"note\":\"a second one\"}},\"localizations\":{\"de\":{\"titles/t1/name\":\"Direktorin\"}},"
    "\"vCardProps\":[[\"gender\",{},\"text\",\"F\"],[\"x-shoe-size\",{\"x-in\":\"EU; paper\"},\"unknown\",\"38\"]],\"example.com:extra\":{\"deep\":[1,2.5,{\"x\":null}],\"a/b~c\":\"\"}}";
