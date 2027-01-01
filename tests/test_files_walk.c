// uses: base/base.c base/json.c base/loop.c mail/jmap.c mail/jmap_net.c mail/jmap_auth.c mail/jmap_sync.c mail/jmap_ops.c mail/jmap_bring.c mail/jmap_send.c pim/mime.c pim/mime_head.c pim/mime_write.c mail/jmap_blob.c mail/jmap_search.c mail/jmap_map.c mail/draft_json.c mail/parts.c mail/store.c net/url.c crypto/*.c draw/image*.c sys/box_image.c sys/box.c sys/box_lock.c draw/inflate.c pim/zone.c pim/ics*.c pim/charset.c pim/mime_code.c mail/plain.c mail/principal.c
// The files of a draft at every step at which something can happen to them: files_walk in test_jmap.c, whose server it needs
#define WALKS true
#include "test_jmap.c"
