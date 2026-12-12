/* KickWii: fills a chat message (tchat_t) from raw Kick text. Depends only on tv.h types, so it is host-testable. */
#ifndef CHAT_EMOTE_H
#define CHAT_EMOTE_H
#include "tv.h"
typedef void (*emote_seen_fn)(unsigned long id, const char *name);
/* Writes the display text into m->text (every "[emote:ID:NAME]" becomes ":NAME:", never leaves the raw token or the
   numeric id) and records up to TC_NEMO emotes in m->ne/eat/elen/eid so they can be drawn as images. Other fields of m
   are untouched. seen (optional) is called for every complete emote. */
void emote_fill(const char *in, tchat_t *m, emote_seen_fn seen);
#endif
