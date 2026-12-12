/* KickWii: Kick chat text -> tchat_t (display text + emote positions). See chat_emote.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "chat_emote.h"
#include "emote_text.h"

typedef struct { tchat_t *m; emote_seen_fn seen; } fill_ctx_t;

static void fill_cb(void *u, const char *id, const char *nm, int at, int len) {
    fill_ctx_t *c = u;
    tchat_t *m = c->m;
    if (c->seen) c->seen(strtoul(id, NULL, 10), nm);
    /* beyond TC_NEMO the emote just stays as ":nombre:" text (no image, never the numeric code) */
    if (m->ne < TC_NEMO && at < 65535 && len < 65535) {
        m->eat[m->ne] = (unsigned short)at;
        m->elen[m->ne] = (unsigned short)len;
        snprintf(m->eid[m->ne], sizeof(m->eid[0]), "%s", id);
        m->ne++;
    }
}

void emote_fill(const char *in, tchat_t *m, emote_seen_fn seen) {
    fill_ctx_t c = { m, seen };
    m->ne = 0;
    emote_text_render(in, m->text, sizeof(m->text), fill_cb, &c);
}

/* vista previa del teclado (no anota "vistos") */
void emote_parse_preview(const char *in, tchat_t *m) {
    memset(m, 0, sizeof(*m));
    emote_fill(in, m, NULL);
}
