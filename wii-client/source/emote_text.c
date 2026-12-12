/* KickWii: Kick emote tokens -> display text. See emote_text.h. Pure C, host-testable. */
#include <string.h>
#include <stdio.h>
#include "emote_text.h"

#define TOK "[emote:"
#define TOKL 7

static int is_digit(char c) { return c >= '0' && c <= '9'; }
/* characters allowed in a name: printable, no space, no brackets, no colon */
static int name_ch(unsigned char c) { return c > 32 && c != 127 && c != '[' && c != ']' && c != ':'; }

/* Parses what follows "[emote:" at p. Fills id/name (NUL terminated) and returns:
   2 = complete valid token "[emote:DIGITS:NAME]" (1..20 digits, no spaces, name <= EMOTE_NAME_MAX)
   1 = salvaged: has a name but the token is malformed (id is "")
   0 = nothing usable: the consumed bytes are dropped.
   *used = bytes consumed after "[emote:". A malformed token is consumed as a whole (any number of id
   digits, spaces before ':' or ']', extra colons, spaces around the name), so no digits or ":NAME]"
   fragment is ever left behind as text. */
static int is_sp(char c) { return c == ' ' || c == '\t'; }
static int parse_after(const char *p, char *id, char *name, int *used) {
    int i = 0, nd = 0, idlen = 0, nondig = 0, clean = 1, n = 0, total = 0;
    id[0] = name[0] = 0;
    /* id part: any number of digits; a run of spaces only if a digit, ':' or ']' follows it;
       at most 24 other characters (no space/brackets) */
    for (;;) {
        char c = p[i];
        if (!c || c == ':' || c == ']' || c == '[') break;
        if (is_sp(c)) {
            int k = i; while (is_sp(p[k])) k++;
            if (p[k] == ':' || p[k] == ']' || is_digit(p[k])) { clean = 0; i = k; continue; }
            break;
        }
        if ((unsigned char)c < 33) break;
        if (!is_digit(c)) { clean = 0; if (++nondig > 24) break; }
        if (nd < EMOTE_ID_MAX) id[nd++] = c;
        idlen++; i++;
    }
    id[nd] = 0;
    if (p[i] != ':') {                       /* no name: drop the (partial) id, and a closing ']' */
        if (p[i] == ']') i++;
        *used = i; id[0] = 0; return 0;
    }
    if (idlen < 1 || idlen > EMOTE_ID_MAX) clean = 0;
    while (p[i] == ':') { if (n++) clean = 0; i++; }      /* "::" */
    n = 0;
    {   /* "[emote:12: KEKW]": spaces before a name that is closed by ']' */
        int k = i; while (is_sp(p[k])) k++;
        if (k > i) { int m = k; while (name_ch((unsigned char)p[m])) m++; if (m > k && p[m] == ']') { i = k; clean = 0; } }
    }
    while (p[i] && name_ch((unsigned char)p[i])) {
        if (n < EMOTE_NAME_MAX) name[n++] = p[i];
        total++; i++;
    }
    name[n] = 0;
    if (total > EMOTE_NAME_MAX) clean = 0;
    if (p[i] != ']') {   /* "KE:KW]", "KEKW  ]", ":  ]": the rest of the token up to its ']' goes too */
        int k = i; while (p[k] == ':' || name_ch((unsigned char)p[k])) k++;
        while (is_sp(p[k])) k++;
        if (p[k] == ']') { i = k; clean = 0; }
    }
    int closed = p[i] == ']';
    if (closed) i++;
    *used = i;
    if (!n) { id[0] = 0; return 0; }
    if (closed && clean) return 2;
    id[0] = 0;
    return 1;
}

int emote_text_render(const char *in, char *out, int cap, emote_text_cb cb, void *user) {
    int j = 0;
    if (!out || cap <= 0) return 0;
    if (!in) { out[0] = 0; return 0; }
    for (int i = 0; in[i] && j < cap - 1;) {
        if (!strncmp(in + i, TOK, TOKL)) {
            char id[EMOTE_ID_MAX + 8], nm[EMOTE_NAME_MAX + 2]; int used = 0;
            int r = parse_after(in + i + TOKL, id, nm, &used);
            i += TOKL + used;
            if (r) {
                int need = (int)strlen(nm) + 2;
                if (j + need > cap - 1) break;          /* does not fit: stop, never half a name */
                out[j] = ':'; memcpy(out + j + 1, nm, need - 2); out[j + need - 1] = ':';
                if (r == 2 && cb) cb(user, id, nm, j, need);
                j += need;
            }
            continue;
        }
        if (in[i] == '[') {              /* message cut inside the "[emote:" prefix itself: drop that stub */
            size_t r = strlen(in + i);
            if (r >= 3 && r < TOKL && !strncmp(in + i, TOK, r)) break;
        }
        out[j++] = in[i++];
    }
    out[j] = 0;
    return j;
}

int emote_text_plain(const char *in, char *out, int cap) { return emote_text_render(in, out, cap, NULL, NULL); }

int emote_text_safe_len(const char *s, int max) {
    int n = (int)strlen(s);
    if (n <= max) return n;
    int k = max;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;   /* do not cut a UTF-8 sequence */
    /* if a "[emote:" opened before k and is not closed before k, cut before it */
    for (int i = k - 1; i >= 0 && k - i < 160; i--) {
        if (s[i] == ']' || s[i] == ' ') break;
        if (s[i] == '[') { if (!strncmp(s + i, TOK, TOKL)) k = i; break; }
    }
    return k;
}

int emote_text_wire(const char *id, const char *name, char *out, int cap) {
    if (out && cap > 0) out[0] = 0;
    if (!id || !name || !out || !id[0] || !name[0]) return 0;
    size_t li = strlen(id), ln = strlen(name);
    if (li > EMOTE_ID_MAX || ln > EMOTE_NAME_MAX) return 0;
    for (size_t i = 0; i < li; i++) if (!is_digit(id[i])) return 0;
    for (size_t i = 0; i < ln; i++) if (!name_ch((unsigned char)name[i])) return 0;
    if ((int)(TOKL + li + 1 + ln + 2) + 1 > cap) return 0;
    snprintf(out, cap, "[emote:%s:%s] ", id, name);
    return 1;
}

int emote_text_insert(char *buf, int max, int *len, const char *ins) {
    if (!buf || !len || !ins || !ins[0] || *len < 0 || *len > max) return 0;
    int li = (int)strlen(ins);
    while (li > 0 && ins[li - 1] == ' ') li--;
    if (li <= 0) return 0;
    int sep = (*len && buf[*len - 1] != ' ') ? 1 : 0;
    if (*len + sep + li + 1 > max) return 0;         /* token + separators must fit completely */
    if (sep) buf[(*len)++] = ' ';
    memcpy(buf + *len, ins, li); *len += li;
    buf[(*len)++] = ' ';
    buf[*len] = 0;
    return 1;
}

void emote_text_backspace(char *buf, int *len) {
    if (!*len) return;
    if (buf[*len - 1] == ']') {          /* a whole [emote:ID:NAME] is removed at once */
        for (int i = *len - 1; i >= 0 && *len - i <= 7 + 24 + 1 + EMOTE_NAME_MAX + 2; i--) {
            if (buf[i] == ' ') break;
            if (!strncmp(buf + i, TOK, TOKL)) {
                char id[EMOTE_ID_MAX + 8], nm[EMOTE_NAME_MAX + 2]; int used = 0;
                parse_after(buf + i + TOKL, id, nm, &used);
                if (i + TOKL + used == *len) { *len = i; buf[*len] = 0; return; }
                break;
            }
        }
    }
    (*len)--;
    while (*len > 0 && ((unsigned char)buf[*len] & 0xC0) == 0x80) (*len)--;
    buf[*len] = 0;
}

const char *emote_text_preview_tail(const char *buf, int tail) {
    int L = (int)strlen(buf);
    if (L <= tail) return buf;
    const char *s = buf + L - tail;
    /* if the window starts inside a "[emote:ID:NAME]" token, start at the token itself (never show a cut token) */
    const char *lo = s - (7 + 24 + 1 + EMOTE_NAME_MAX + 2) > buf ? s - (7 + 24 + 1 + EMOTE_NAME_MAX + 2) : buf;
    for (const char *p = s; p >= lo; p--) {
        if (*p == ' ') break;
        if (*p == ']' && p != s) break;
        if (*p == '[') { if (!strncmp(p, TOK, TOKL)) { const char *q = p; while (q < s && *q != ']') q++; if (q >= s) s = p; } break; }
    }
    while (s > buf && ((unsigned char)*s & 0xC0) == 0x80) s--;      /* do not start inside a UTF-8 sequence */
    return s;
}
