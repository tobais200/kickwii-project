/* KickWii: conversion of Kick emote tokens ("[emote:ID:NAME]") into display text.
   Pure C (no libogc) so it can be unit-tested on the host (see hosttest-emotes/).
   The user must never see the raw token or its numeric id: a complete token becomes ":NAME:"
   and a broken/truncated one is salvaged to ":NAME:" (or dropped when it has no name). */
#ifndef EMOTE_TEXT_H
#define EMOTE_TEXT_H

#define EMOTE_ID_MAX   20   /* max digits of an emote id (matches emote_url) */
#define EMOTE_NAME_MAX 63   /* max chars of an emote name we keep */

/* Called for every COMPLETE and valid token written to out: id = digits, name = emote name,
   at/len = position and length of the ":NAME:" text inside out. */
typedef void (*emote_text_cb)(void *user, const char *id, const char *name, int at, int len);

/* Converts every "[emote:ID:NAME]" in "in" to ":NAME:" in "out" (NUL-terminated, at most cap-1 bytes).
   Anything that merely starts with "[emote:" but is not a valid complete token (truncated, no name,
   non numeric id, name too long...) is salvaged to ":NAME:" or dropped; "[emote:" and the numeric id are
   never copied to out. Output stops cleanly (no partial ":NAME:") when it does not fit.
   cb may be NULL. Returns the length written. */
int emote_text_render(const char *in, char *out, int cap, emote_text_cb cb, void *user);

/* Same as emote_text_render without callback. */
int emote_text_plain(const char *in, char *out, int cap);

/* Length in bytes of the longest prefix of s (at most max bytes) that does not cut a
   "[emote:ID:NAME]" token or a UTF-8 sequence in half. */
int emote_text_safe_len(const char *s, int max);

/* Builds the wire form "[emote:ID:NAME] " (with trailing space) into out. Returns 1 if it fits
   completely (id digits, name without spaces/brackets/colons), 0 otherwise (out is left empty). */
int emote_text_wire(const char *id, const char *name, char *out, int cap);

/* ---- on-screen keyboard helpers (used by ui.c / auth_ui.c; pure so the buffer logic is unit-tested) ---- */

/* Inserts an emote (the "[emote:ID:NAME]" text from emote_text_wire, with or without trailing space) at the end of
   buf (capacity max+1), separated by spaces. Returns 1 if inserted, 0 if it would not fit completely
   (buf and *len are left untouched, so a token is never cut in half). */
int emote_text_insert(char *buf, int max, int *len, const char *ins);

/* Backspace: removes a whole "[emote:ID:NAME]" token when the cursor is right after one, else one UTF-8 character. */
void emote_text_backspace(char *buf, int *len);

/* Where the keyboard field preview should start: the last ~tail bytes of buf, moved forward so it never starts in
   the middle of a "[emote:ID:NAME]" token (a cut token would show its numeric id) nor in a UTF-8 sequence. */
const char *emote_text_preview_tail(const char *buf, int tail);

#endif
