/* KickWii host tests: Kick emotes must never show "[emote:ID:NAME]" / the numeric id, in the chat feed or in the keyboard. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tv.h"
#include "chat_emote.h"
#include "emote_text.h"

static int nchecks, nfail;
#define CHECK(c) do { nchecks++; if (!(c)) { nfail++; printf("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define STEP(x) do { printf("  %-84s", x); fflush(stdout); fails0 = nfail; } while (0)
#define OK() do { puts(nfail == fails0 ? "ok" : "FAILED"); } while (0)
static int fails0;

/* ---- helpers ------------------------------------------------------------------------------------------------ */
static const char *NAMES[] = { "KEKW", "emojiAngel", "benjazpapitayuncabro", "Pog", "collectiblesGoldenKEKW", "LUL", "xdd", "ñandú", "OMEGALUL", "sadge" };
#define NN ((int)(sizeof NAMES / sizeof NAMES[0]))
static unsigned long id_of(int k) { return 40000UL + (unsigned long)k * 37 + 11; }   /* 5-digit ids (4xxxx), never inside names/text */

/* builds "texto [emote:ID:NAME] ..." with n emotes; distinct = every emote different, else cycles 3 emotes */
static int g_dense;   /* 1: short names (e<k>) so 30+ emotes fit in a real 500-byte Kick message */
static int build(char *out, int cap, int n, int distinct, int glue) {
    int j = 0; out[0] = 0;
    for (int k = 0; k < n; k++) {
        int e = distinct ? k : k % 3;
        const char *nm = NAMES[e % NN]; char nmv[80];
        if (distinct && e >= NN) { snprintf(nmv, sizeof nmv, "%s%d", NAMES[e % NN], e); nm = nmv; }
        if (g_dense) { snprintf(nmv, sizeof nmv, "e%d", e); nm = nmv; }
        int w = snprintf(out + j, cap - j, "%s[emote:%lu:%s]", (k && !glue) ? " " : (k ? "" : "hola "), id_of(e), nm);
        if (w < 0 || w >= cap - j) return -1;
        j += w;
    }
    return j;
}
/* the displayed text must show no raw token and no numeric id of the ids used in build() */
static int leaks(const char *shown, int n, int distinct) {
    if (strstr(shown, "[emote") || strstr(shown, "emote:") || strstr(shown, "[em")) return 1;
    for (int k = 0; k < n; k++) { char b[24]; snprintf(b, sizeof b, "%lu", id_of(distinct ? k : k % 3)); if (strstr(shown, b)) return 1; }
    return 0;
}
static int count_sub(const char *s, const char *sub) { int n = 0; for (; (s = strstr(s, sub)); s += strlen(sub)) n++; return n; }

static tchat_t M;
static int cbn; static struct { char id[24], nm[64]; int at, len; } cbr[4];
static void cb_rec(void *u, const char *id, const char *nm, int at, int len) { (void)u; if (cbn < 4) { snprintf(cbr[cbn].id, 24, "%s", id); snprintf(cbr[cbn].nm, 64, "%s", nm); cbr[cbn].at = at; cbr[cbn].len = len; } cbn++; }
static void cb_count(void *u, const char *i, const char *n, int a, int l) { (void)u; (void)i; (void)n; (void)a; (void)l; cbn++; }
static int seen_n; static unsigned long seen_ids[200]; static char seen_names[200][64];
static void on_seen(unsigned long id, const char *nm) { if (seen_n < 200) { seen_ids[seen_n] = id; snprintf(seen_names[seen_n], 64, "%s", nm); } seen_n++; }

/* checks that every recorded emote span matches ":name:" and that spans are ordered / inside text */
static int spans_ok(const tchat_t *m) {
    int len = (int)strlen(m->text), prev_end = 0;
    for (int i = 0; i < m->ne; i++) {
        int at = m->eat[i], l = m->elen[i];
        if (at < prev_end || l < 3 || at + l > len) return 0;
        if (m->text[at] != ':' || m->text[at + l - 1] != ':') return 0;
        for (const char *q = m->eid[i]; *q; q++) if (*q < '0' || *q > '9') return 0;
        if (!m->eid[i][0] || strlen(m->eid[i]) > 20) return 0;
        prev_end = at + l;
    }
    return 1;
}

/* ================================================================================================================ */
int main(void) {
    char raw[4096], out[4096];
    printf("KickWii emote host tests (sizeof(tchat_t)=%zu, TC_TEXT=%d, TC_NEMO=%d)\n", sizeof(tchat_t), TC_TEXT, TC_NEMO);

    /* -- A. token parser ------------------------------------------------------------------------------------- */
    printf("A. emote_text_render\n");
    STEP("A1 one token -> :NAME:, callback gets id/name/position");
    { cbn = 0;
      int n = emote_text_render("hi [emote:39261:KEKW] yo", out, sizeof out, cb_rec, NULL);
      CHECK(!strcmp(out, "hi :KEKW: yo")); CHECK(n == 12); CHECK(cbn == 1); CHECK(!strcmp(cbr[0].id, "39261")); CHECK(!strcmp(cbr[0].nm, "KEKW")); CHECK(cbr[0].at == 3 && cbr[0].len == 6); }
    OK();
    STEP("A2 plain text / unrelated brackets / NULL / empty are untouched");
    { emote_text_plain("hola [mundo] :x: [emote 5] emote:5", out, sizeof out); CHECK(!strcmp(out, "hola [mundo] :x: [emote 5] emote:5"));
      emote_text_plain("", out, sizeof out); CHECK(!out[0]); emote_text_plain(NULL, out, sizeof out); CHECK(!out[0]); }
    OK();
    STEP("A3 two tokens glued together keep both");
    { emote_text_plain("[emote:1:A][emote:2:B]", out, sizeof out); CHECK(!strcmp(out, ":A::B:")); }
    OK();
    STEP("A4 malformed tokens never leak the id or the wrapper");
    { struct { const char *in, *want; } t[] = {
        { "[emote:123:NAME", ":NAME:" },                 /* truncated, no closing bracket */
        { "[emote:123:NA", ":NA:" },
        { "[emote:123:", "" },                           /* cut right after the id colon */
        { "[emote:123", "" },                            /* cut inside the id */
        { "[emote:", "" },
        { "[emote:12", "" },
        { "[emote:123]", "" },                           /* no name */
        { "[emote::NAME]", ":NAME:" },                   /* no id */
        { "[emote:abc:NAME]", ":NAME:" },                /* non numeric id */
        { "[emote:123456789012345678901:NAME]", ":NAME:" }, /* 21 digits */
        { "a [emote:123:NAME x", "a :NAME: x" },         /* name ended by a space, no bracket */
        { "[emote:123:NAME]]", ":NAME:]" },
        { "x[emote:1:A]y", "x:A:y" },
        { "[emote:[emote:7:B]", ":B:" },                 /* nested/garbage: id part cut by '[' */
      };
      for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) { emote_text_plain(t[i].in, out, sizeof out); if (strcmp(out, t[i].want)) printf("\n      '%s' -> '%s' (want '%s')\n", t[i].in, out, t[i].want); CHECK(!strcmp(out, t[i].want)); CHECK(!strstr(out, "emote")); } }
    OK();
    STEP("A5 name of 64+ chars: salvaged cut to 63, never an image/id");
    { char nm[100]; memset(nm, 'x', 80); nm[80] = 0; snprintf(raw, sizeof raw, "[emote:123:%s]", nm); cbn = 0;
      emote_text_render(raw, out, sizeof out, cb_count, NULL); CHECK(cbn == 0); CHECK(strlen(out) == 63 + 2); CHECK(!strstr(out, "123")); }
    OK();
    STEP("A6 utf-8 names and a long (63) valid name are kept intact");
    { emote_text_plain("[emote:7:ñandú] [emote:8:日本語]", out, sizeof out); CHECK(!strcmp(out, ":ñandú: :日本語:"));
      char nm[64]; memset(nm, 'n', 63); nm[63] = 0; snprintf(raw, sizeof raw, "[emote:9:%s]", nm); cbn = 0;
      emote_text_render(raw, out, sizeof out, cb_count, NULL); CHECK(cbn == 1); }
    OK();
    STEP("A7 every output capacity 1..80: NUL-terminated, never half a :NAME:, never a leak");
    { const char *in = "a [emote:4000011:KEKW] b [emote:4000048:emojiAngel] c [emote:4000085:Pog]";
      for (int cap = 1; cap <= 80; cap++) { memset(out, 'Z', sizeof out); int n = emote_text_render(in, out, cap, NULL, NULL);
        CHECK(n < cap); CHECK(out[n] == 0); CHECK(!strstr(out, "4000")); CHECK(!strstr(out, "[e"));
        /* colons come in pairs (no half :NAME) */ CHECK(count_sub(out, ":") % 2 == 0); } }
    OK();
    STEP("A8 property: cutting a 20-emote message at EVERY byte never leaks the wrapper or an id");
    { build(raw, sizeof raw, 20, 1, 0); int L = (int)strlen(raw);
      for (int cut = 0; cut <= L; cut++) { char c = raw[cut]; raw[cut] = 0; emote_text_plain(raw, out, sizeof out); raw[cut] = c; CHECK(!leaks(out, 20, 1)); } }
    OK();

    /* -- B. chat messages (emote_fill) ----------------------------------------------------------------------- */
    printf("B. chat feed: emote_fill\n");
    static const int counts[] = { 1, 2, 8, 9, 20, 24, 32, 40 };
    for (unsigned ci = 0; ci < sizeof counts / sizeof counts[0]; ci++) for (int distinct = 0; distinct <= 1; distinct++) {
        int n = counts[ci]; char title[100]; snprintf(title, sizeof title, "B%u %d emotes, %s: all rendered as images, no raw code", ci + 1, n, distinct ? "distinct" : "repeated");
        STEP(title);
        g_dense = n >= 24; int L = build(raw, sizeof raw, n, distinct, 0); CHECK(L > 0);   /* (n >= 24 uses short names; > ~29 emotes is more than a real 500-byte message holds: hostile/odd input) */
        memset(&M, 0, sizeof M); seen_n = 0; emote_fill(raw, &M, on_seen);
        CHECK(!leaks(M.text, n, distinct)); CHECK(M.ne == n); CHECK(spans_ok(&M)); CHECK(seen_n == n);
        CHECK(count_sub(M.text, ":") == 2 * n);          /* every emote is present exactly once as :name: */
        for (int i = 0; i < M.ne; i++) { char want[24]; int e = distinct ? i : i % 3; snprintf(want, sizeof want, "%lu", id_of(e)); CHECK(!strcmp(M.eid[i], want)); }
        OK();
    }
    g_dense = 0;
    STEP("B9 emotes glued with no spaces (24) still all get an image slot");
    { g_dense = 0; build(raw, sizeof raw, 24, 1, 1); memset(&M, 0, sizeof M); emote_fill(raw, &M, NULL); CHECK(M.ne == 24); CHECK(!leaks(M.text, 24, 1)); CHECK(spans_ok(&M)); }
    OK();
    STEP("B10 overflow: 41, 60 and 150 emotes (more than TC_NEMO): no leak, extra ones stay as :NAME: text");
    { g_dense = 1; int ns[] = { TC_NEMO + 1, 60, 150 };
      for (int a = 0; a < 3; a++) for (int distinct = 0; distinct <= 1; distinct++) {
        int n = ns[a]; build(raw, sizeof raw, n, distinct, 1); memset(&M, 0, sizeof M); emote_fill(raw, &M, NULL);
        /* text may be cut at TC_TEXT; what is shown must still be clean */
        CHECK(!leaks(M.text, n, distinct)); CHECK(M.ne == TC_NEMO || (int)strlen(M.text) >= TC_TEXT - 40); CHECK(spans_ok(&M));
        CHECK(count_sub(M.text, ":") % 2 == 0);
        CHECK(count_sub(M.text, ":") / 2 >= TC_NEMO + 1); } g_dense = 0; }
    OK();
    STEP("B11 overflow with tiny tokens: 90 x \"[emote:1:a]\" -> 40 images + 50 as \":a:\" text");
    { raw[0] = 0; for (int k = 0; k < 90; k++) strcat(raw, "[emote:1:a] "); memset(&M, 0, sizeof M); emote_fill(raw, &M, NULL);
      CHECK(M.ne == TC_NEMO); CHECK(count_sub(M.text, ":a:") == 90); CHECK(!strstr(M.text, "emote")); CHECK(spans_ok(&M)); }
    OK();
    STEP("B12 a full 500-byte Kick message with ~40 emotes fits whole (no tail lost, v1.8 cut at 200 bytes)");
    { raw[0] = 0; int k = 0; while (strlen(raw) + 12 <= 500) { strcat(raw, "[emote:77:a] "); k++; } int rl = (int)strlen(raw);
      memset(&M, 0, sizeof M); emote_fill(raw, &M, NULL); CHECK(rl <= 500 && rl > 400); CHECK(count_sub(M.text, ":a:") == k); CHECK(M.ne == (k < TC_NEMO ? k : TC_NEMO)); CHECK(strlen(M.text) < sizeof M.text); }
    OK();
    STEP("B13 mixed real-looking message: text + 3 emotes + mention + url");
    { memset(&M, 0, sizeof M);
      emote_fill("@tobais gracias [emote:37226:KEKW] mira https://kick.com/x [emote:1730752:emojiAngel][emote:3328352:benjazpapitayuncabro] fin", &M, NULL);
      CHECK(!strcmp(M.text, "@tobais gracias :KEKW: mira https://kick.com/x :emojiAngel::benjazpapitayuncabro: fin")); CHECK(M.ne == 3); CHECK(spans_ok(&M)); CHECK(!strcmp(M.eid[1], "1730752")); }
    OK();
    STEP("B14 REPLAY bug: a message cut at 200 bytes mid-token (old rpmsg_t text[200]) is shown clean at every cut");
    { build(raw, sizeof raw, 12, 1, 0); int L = (int)strlen(raw);
      for (int cut = 0; cut <= L; cut++) { char c = raw[cut]; raw[cut] = 0; memset(&M, 0, sizeof M); emote_fill(raw, &M, NULL); raw[cut] = c; CHECK(!leaks(M.text, 12, 1)); CHECK(spans_ok(&M)); } }
    OK();
    STEP("B15 seen callback gets only complete valid tokens (id, name)");
    { seen_n = 0; memset(&M, 0, sizeof M); emote_fill("[emote:5:A] [emote:x:B] [emote:6:C] [emote:7:D", &M, on_seen);
      CHECK(seen_n == 2); CHECK(seen_ids[0] == 5 && !strcmp(seen_names[0], "A")); CHECK(seen_ids[1] == 6 && !strcmp(seen_names[1], "C")); CHECK(!strcmp(M.text, ":A: :B: :C: :D:")); CHECK(M.ne == 2); }
    OK();
    STEP("B16 the text array can hold every Kick message: converted text is never longer than the raw 500 bytes");
    { build(raw, sizeof raw, 40, 1, 0); raw[500] = 0; emote_text_plain(raw, out, sizeof out); CHECK(strlen(out) <= strlen(raw)); CHECK(sizeof M.text >= 500 + 1); }
    OK();
    STEP("B17 emote_parse_preview (keyboard preview) uses the same clean conversion");
    { static tchat_t P; build(raw, sizeof raw, 30, 1, 0); emote_parse_preview(raw, &P); CHECK(!leaks(P.text, 30, 1)); CHECK(P.ne == 30); CHECK(spans_ok(&P)); }
    OK();

    /* -- C. keyboard / input box ------------------------------------------------------------------------------ */
    printf("C. keyboard: wire payload, preview and limits\n");
    STEP("C1 emote_text_wire builds the exact Kick payload and rejects anything unsafe");
    { char w[128]; CHECK(emote_text_wire("37226", "KEKW", w, sizeof w) && !strcmp(w, "[emote:37226:KEKW] "));
      CHECK(!emote_text_wire("", "KEKW", w, sizeof w) && !w[0]); CHECK(!emote_text_wire("12a", "KEKW", w, sizeof w));
      CHECK(!emote_text_wire("1", "KE KW", w, sizeof w)); CHECK(!emote_text_wire("1", "KE:KW", w, sizeof w)); CHECK(!emote_text_wire("1", "KE]W", w, sizeof w));
      CHECK(!emote_text_wire("123456789012345678901", "A", w, sizeof w));
      char small[20]; CHECK(!emote_text_wire("1730752", "emojiAngel", small, sizeof small) && !small[0]);   /* would be cut: refused, not truncated */
      char exact[64]; CHECK(emote_text_wire("1730752", "emojiAngel", exact, sizeof exact)); CHECK(strlen(exact) == 7 + 7 + 1 + 10 + 1 + 1);
      char lim[28]; CHECK(emote_text_wire("1", "A", lim, 13) && !emote_text_wire("1", "A", lim, 12) && !lim[0]); }   /* "[emote:1:A] " = 12 chars + NUL */
    OK();
    STEP("C2 inserting 1, 8, 20, 28 emotes (28 = most a 500-byte message holds): wire payload intact, no code shown");
    { int ns[] = { 1, 8, 20, 28 };
      for (int a = 0; a < 4; a++) { char buf[501] = "hola"; int len = 4, n = ns[a];
        for (int k = 0; k < n; k++) { char w[128], nm[64]; if (n >= 20) snprintf(nm, sizeof nm, "e%d", k); else snprintf(nm, sizeof nm, "%s%d", NAMES[k % NN], k); char id[24]; snprintf(id, sizeof id, "%lu", id_of(k));
          CHECK(emote_text_wire(id, nm, w, sizeof w)); int ok = emote_text_insert(buf, 500, &len, w); if (!ok) { printf("\n      insert %d/%d refused at len %d\n", k, n, len); } CHECK(ok); }
        CHECK(len == (int)strlen(buf)); CHECK(len <= 500);
        /* wire: every token complete and exactly as picked */
        int toks = count_sub(buf, "[emote:"), closes = count_sub(buf, "]"); CHECK(toks == n && closes == n);
        char *p = buf + 5; for (int k = 0; k < n; k++) { char want[160]; if (n >= 20) snprintf(want, sizeof want, "[emote:%lu:e%d]", id_of(k), k); else snprintf(want, sizeof want, "[emote:%lu:%s%d]", id_of(k), NAMES[k % NN], k); CHECK(!strncmp(p, want, strlen(want))); p += strlen(want) + 1; }
        /* Enviar line + keyboard field preview: no code */
        emote_text_plain(buf, out, sizeof out); CHECK(!leaks(out, n, 1)); CHECK(count_sub(out, ":") == 2 * n);
        static tchat_t P; emote_parse_preview(emote_text_preview_tail(buf, 300), &P); CHECK(!leaks(P.text, n, 1)); CHECK(spans_ok(&P)); } }
    OK();
    STEP("C3 fill the box to the limit: an emote that does not fit completely is refused, buffer unchanged, never a cut token");
    { char buf[501] = ""; int len = 0, k = 0, refused = 0;
      for (k = 0; k < 80; k++) { char w[128], id[24]; snprintf(id, sizeof id, "%lu", id_of(k)); emote_text_wire(id, "emojiAstonished", w, sizeof w);
        char before[501]; memcpy(before, buf, sizeof buf); int bl = len;
        if (!emote_text_insert(buf, 500, &len, w)) { refused++; CHECK(len == bl && !memcmp(before, buf, sizeof buf)); break; } }
      CHECK(refused == 1); CHECK(len <= 500); CHECK(len > 500 - 45);
      CHECK(count_sub(buf, "[emote:") == count_sub(buf, "]")); CHECK(buf[len - 1] == ' ');
      emote_text_plain(buf, out, sizeof out); CHECK(!strstr(out, "[e")); CHECK(!strstr(out, "4000")); }
    OK();
    STEP("C4 text typed right up to the limit then an emote: refused cleanly at every length 440..500");
    { for (int pre = 440; pre <= 500; pre++) { char buf[501]; memset(buf, 'a', pre); buf[pre] = 0; int len = pre;
        char before[501]; memcpy(before, buf, sizeof buf); int ok = emote_text_insert(buf, 500, &len, "[emote:1730752:emojiAngel] ");
        if (ok) { CHECK(len <= 500); CHECK(len == (int)strlen(buf)); CHECK(count_sub(buf, "[emote:1730752:emojiAngel]") == 1); CHECK(buf[len - 1] == ' '); }
        else { CHECK(len == pre); CHECK(!memcmp(before, buf, sizeof buf)); CHECK(pre + 1 + 26 + 1 > 500); } } }
    OK();
    STEP("C5 backspace removes a whole token (after its trailing space), then characters; never leaves a half token");
    { char buf[501] = ""; int len = 0; emote_text_insert(buf, 500, &len, "[emote:1:AA] "); emote_text_insert(buf, 500, &len, "[emote:22:BB]"); for (const char *t = "xy"; *t; t++) { buf[len++] = *t; buf[len] = 0; }
      /* "[emote:1:AA] [emote:22:BB] xy"? no: typed chars are appended after the trailing space */
      CHECK(!strcmp(buf, "[emote:1:AA] [emote:22:BB] xy"));
      emote_text_backspace(buf, &len); emote_text_backspace(buf, &len); CHECK(!strcmp(buf, "[emote:1:AA] [emote:22:BB] "));
      emote_text_backspace(buf, &len); CHECK(!strcmp(buf, "[emote:1:AA] [emote:22:BB]"));
      emote_text_backspace(buf, &len); CHECK(!strcmp(buf, "[emote:1:AA] ")); CHECK(len == 13);
      emote_text_backspace(buf, &len); emote_text_backspace(buf, &len); CHECK(!buf[0] && len == 0); emote_text_backspace(buf, &len); CHECK(len == 0); }
    OK();
    STEP("C6 backspace on 30 inserted emotes removes one token per press and keeps every remaining token complete");
    { char buf[501] = ""; int len = 0; for (int k = 0; k < 30; k++) { char w[64]; snprintf(w, sizeof w, "[emote:%d:E%d]", 100 + k, k); emote_text_insert(buf, 500, &len, w); }
      for (int k = 29; k >= 0; k--) { emote_text_backspace(buf, &len); emote_text_backspace(buf, &len);   /* trailing space + token */
        CHECK(count_sub(buf, "[emote:") == k); CHECK(count_sub(buf, "]") == k); CHECK(len == (int)strlen(buf)); } CHECK(len == 0); }
    OK();
    STEP("C7 backspace on plain text, utf-8 and a typed look-alike (not a token) removes one character");
    { char buf[64] = "ma\xc3\xb1" "ana]"; int len = (int)strlen(buf); emote_text_backspace(buf, &len); CHECK(!strcmp(buf, "ma\xc3\xb1" "ana"));
      emote_text_backspace(buf, &len); emote_text_backspace(buf, &len); emote_text_backspace(buf, &len); emote_text_backspace(buf, &len); CHECK(!strcmp(buf, "ma"));
      strcpy(buf, "a [emote:5 b]"); len = (int)strlen(buf); emote_text_backspace(buf, &len); CHECK(!strcmp(buf, "a [emote:5 b")); }
    OK();
    STEP("C8 preview tail never starts inside a token (no id/name fragment) for any buffer length / tail size");
    { char buf[501] = ""; int len = 0; for (int k = 0; k < 14; k++) { char w[80]; snprintf(w, sizeof w, "[emote:%lu:%s]", id_of(k), NAMES[k % NN]); emote_text_insert(buf, 500, &len, w); if (k % 4 == 1) { buf[len++] = 'o'; buf[len++] = 'k'; buf[len++] = ' '; buf[len] = 0; } }
      for (int L = 1; L <= len; L++) for (int tail = 20; tail <= 300; tail += 7) { char sv = buf[L]; buf[L] = 0;
          const char *t = emote_text_preview_tail(buf, tail); static tchat_t P; emote_parse_preview(t, &P);
          if (leaks(P.text, 14, 1)) { printf("\n      L=%d tail=%d start='%.40s' -> '%s'\n", L, tail, t, P.text); }
          CHECK(!leaks(P.text, 14, 1)); CHECK(spans_ok(&P)); CHECK(t >= buf && t <= buf + L); buf[L] = sv; } }
    OK();
    STEP("C9 preview tail of an all-glued (no spaces) buffer longer than the tail is still clean");
    { raw[0] = 0; for (int k = 0; k < 30; k++) { char w[80]; snprintf(w, sizeof w, "[emote:%lu:%s]", id_of(k), NAMES[k % NN]); strcat(raw, w); }
      for (int tail = 10; tail <= 400; tail += 13) { const char *t = emote_text_preview_tail(raw, tail); static tchat_t P; emote_parse_preview(t, &P); CHECK(!leaks(P.text, 30, 1)); } }
    OK();
    STEP("C10 round trip: what is shown for a typed+picked message and what is sent differ only in the wrapper");
    { char buf[501] = "gg "; int len = 3; const char *pick[] = { "[emote:111:KEKW]", "[emote:222:Pog]", "[emote:333:LUL]" };
      for (int k = 0; k < 3; k++) emote_text_insert(buf, 500, &len, pick[k]);
      emote_text_plain(buf, out, sizeof out); CHECK(!strcmp(out, "gg :KEKW: :Pog: :LUL: ")); CHECK(!strcmp(buf, "gg [emote:111:KEKW] [emote:222:Pog] [emote:333:LUL] ")); }
    OK();

    /* -- D. Round 38 (Wiibot Tester): malformed ids / spaces / colons must be consumed whole --------------- */
    printf("D. malformed tokens consumed whole (R38)\n");
    STEP("D1 30-digit id, 100-digit id, spaces before ':' -> ':KEKW: hola', no digit fragments");
    { char hundred[160]; memset(hundred, '7', 100); hundred[100] = 0;
      char in100[256]; snprintf(in100, sizeof in100, "[emote:%s:KEKW] hola", hundred);
      char in100b[256]; snprintf(in100b, sizeof in100b, "[emote:%s] hola", hundred);
      char in100c[256]; snprintf(in100c, sizeof in100c, "x [emote:%s", hundred);
      struct { const char *in, *want; } t[] = {
        { "[emote:123456789012345678901234567890:KEKW] hola", ":KEKW: hola" },
        { "[emote:12 :KEKW] hola", ":KEKW: hola" },
        { in100, ":KEKW: hola" },
        { in100b, " hola" },
        { in100c, "x " },
        { "[emote:12   :KEKW] hola", ":KEKW: hola" },
        { "[emote: 12:KEKW] hola", ":KEKW: hola" },
        { "[emote:12 34:KEKW] hola", ":KEKW: hola" },
        { "[emote:12::KEKW] hola", ":KEKW: hola" },
        { "[emote:12:::KEKW] hola", ":KEKW: hola" },
        { "[emote:12: KEKW] hola", ":KEKW: hola" },
        { "[emote:12:KEKW ] hola", ":KEKW: hola" },
        { "[emote:12:KE:KW] hola", ":KE: hola" },
        { "[emote:12 ] hola", " hola" },
        { "[emote:12 :] hola", " hola" },
        { "[emote:12:  ] hola", " hola" },
        { "[emote:12 :", "" },
        { "[emote:12 hola", " hola" },                 /* not a token any more: user text kept, id dropped */
        { "[emote:5 b]", " b]" },
      };
      for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) { cbn = 0; emote_text_render(t[i].in, out, sizeof out, cb_count, NULL);
        if (strcmp(out, t[i].want)) printf("\n      '%.60s' -> '%s' (want '%s')\n", t[i].in, out, t[i].want);
        CHECK(!strcmp(out, t[i].want)); CHECK(!strstr(out, "emote")); CHECK(cbn == 0); } }
    OK();
    STEP("D2 the clean form still gives an image (callback) and spaces/long ids never do");
    { cbn = 0; emote_text_render("[emote:12:KEKW]", out, sizeof out, cb_rec, NULL); CHECK(cbn == 1 && !strcmp(cbr[0].id, "12"));
      cbn = 0; emote_text_render("[emote:12345678901234567890:KEKW]", out, sizeof out, cb_rec, NULL); CHECK(cbn == 1);
      cbn = 0; emote_text_render("[emote:123456789012345678901:KEKW]", out, sizeof out, cb_count, NULL); CHECK(cbn == 0 && !strcmp(out, ":KEKW:")); }
    OK();
    STEP("D3 fuzz 200000 malformed tokens (digits/spaces/colons/name/']') + ' hola': no digit, no 'emote' left");
    { unsigned s = 12345u; int bad = 0;
      for (int it = 0; it < 200000; it++) {
        char in[512]; int j = 0;
        #define RND() (s = s * 1103515245u + 12345u, (s >> 16) & 0x7fff)
        j += sprintf(in + j, "%s[emote:", RND() % 3 ? "" : "a ");
        int nid = RND() % 130; for (int k = 0; k < nid && j < 400; k++) in[j++] = RND() % 6 ? (char)('0' + RND() % 10) : ' ';
        int nc = RND() % 3; for (int k = 0; k < nc; k++) in[j++] = ':';
        int ns = RND() % 3; for (int k = 0; k < ns; k++) in[j++] = ' ';
        int nn = RND() % 12; for (int k = 0; k < nn; k++) in[j++] = "KEW"[RND() % 3];
        if (RND() % 4 == 0) { in[j++] = ':'; int m = RND() % 4; for (int k = 0; k < m; k++) in[j++] = 'K'; }
        ns = RND() % 3; for (int k = 0; k < ns; k++) in[j++] = ' ';
        if (RND() % 3) in[j++] = ']';
        in[j] = 0; strcat(in, RND() % 2 ? " hola" : "");
        emote_text_plain(in, out, sizeof out);
        int dig = 0; for (const char *q = out; *q; q++) if (*q >= '0' && *q <= '9') dig = 1;
        if (dig || strstr(out, "emote")) { if (bad++ < 5) printf("\n      '%s' -> '%s'\n", in, out); }
        /* also through the chat path */
        memset(&M, 0, sizeof M); emote_fill(in, &M, NULL); if (!spans_ok(&M) || strstr(M.text, "emote")) bad++;
      }
      CHECK(bad == 0); }
    OK();

    printf("\n%d checks, %d failed\n", nchecks, nfail);
    puts(nfail ? "RESULT: FAIL" : "RESULT: PASS");
    return nfail ? 1 : 0;
}
