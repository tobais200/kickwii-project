/* points.c - KickWii v1.8: puntos del canal (saldo) y recompensas diarias de Kick (boton manual, nunca automatico).
 *
 * Endpoints y campos tomados del JS publico de kick.com (dic. 2026):
 *   GET  kick.com/api/v2/channels/{slug}/channel-points/channel-settings -> {"data":{"channel_points_enabled":bool,...}}
 *   GET  kick.com/api/v2/channels/{slug}/points                          -> {"data":{"points":N}}
 *   GET  web.kick.com/api/v1/gamification/challenges                     -> {"data":[{"id","name","status":"claimable"|
 *                                                                              "in_progress"|"claimed","recurrence",
 *                                                                              "condition":{"progress","threshold"},...}]}
 *   POST web.kick.com/api/v1/gamification/challenges/{id}/claim           -> {"data":{"reveal_type","winner":{"id",...},...}}
 * Se piden con la sesion de la Cuenta TV (tvlink): Authorization: Bearer, Accept JSON y Origin/Referer de kick.com.
 *
 * Todavia no se probaron con un token de TV real, asi que todo falla en silencio: 401/403/404 o un JSON raro ocultan
 * la pastilla o el boton, se anota UNA vez en el log y listo. Nunca se llama a tvlink_rejected() desde aca (la cuenta
 * solo se borra cuando lo confirma tvlink.c), no hay avisos en pantalla salvo el resultado de un reclamo que pidio el
 * usuario, y el video no se entera.
 *
 * Hilo (misma arquitectura que TwitchWii v1.8): uno solo, prioridad 46 (v1.8.4; v1.8.1: 55, antes 60, por encima de la red,
 * el audio y el video; su apreton TLS cada 50 s dejaba sin CPU al reproductor y cortaba el directo en la Wii real; desde
 * v1.8.4 esta debajo de la red 50, el demux/audio 54, el video 56 y el chat 48, y nunca les gana; por debajo del bucle
 * principal), limite duro monotono de 10 s por pedido ademas del de curl, cancelable (cancel + guard_kill_socks
 * del hilo) y la UI nunca lo espera. Pila de 128 KB pedida UNA sola vez a MEM2 (kickwii_mem2_alloc, como el lienzo y
 * las tablas) y reutilizada en cada pedido; si MEM2 no alcanza, LWP_CreateThread la pide a libogc como antes.
 * Ajustes, saldo, desafios y reclamo comparten esa pila, nunca dos pedidos a la vez. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <curl/curl.h>
#ifdef POINTS_HOST_TEST
#include <pthread.h>
#include <time.h>
#include "points_test_shim.h"
#else
#include <gccore.h>
#include <ogc/lwp.h>
#include <ogc/lwp_watchdog.h>
#include "tv.h"
#include "tvlink.h"
#include "guard.h"
#include "dlog.h"
#include "mem2.h"
#endif
#include "points.h"

#ifndef POINTS_KICK_URL
#define POINTS_KICK_URL "https://kick.com"
#endif
#ifndef POINTS_WEB_URL
#define POINTS_WEB_URL "https://web.kick.com"
#endif
#define PTS_PRIO 46   /* v1.8.4: debajo de la red (50), el demux/audio (54) y el video (56) del reproductor. Estaba en 55:
                       * cuando v1.8.1 volvio a red 50 / demux 54, el apreton TLS de puntos (cada 50 s) quedo por ENCIMA de
                       * la red y del audio y les sacaba CPU justo mientras bajaba un segmento. Debajo del chat (48). */
#ifndef PTS_REQ_MS
#define PTS_REQ_MS 10000                 /* limite duro de cada pedido (igual que CURLOPT_TIMEOUT) */
#endif
#define PTS_STUCK_MS (PTS_REQ_MS + 3000)  /* ultimo recurso: se cortan los sockets del hilo */
#ifndef PTS_FIRST_MS
#define PTS_FIRST_MS 4000                /* primer pedido unos segundos despues de arrancar el directo */
#endif
#ifndef PTS_POLL_MS
#define PTS_POLL_MS 50000                /* saldo cada ~50 s */
#endif
#ifndef PTS_CHAL_MS
#define PTS_CHAL_MS 120000               /* desafios cada 2 min (lo mismo que la web: staleTime/refetch de 120 s) */
#endif
#ifndef PTS_RETRY_MS
#define PTS_RETRY_MS 60000
#endif
#define PTS_AFTER_CLAIM_MS 1500
#define PTS_STACK (128 * 1024)

static uint64_t pts_millis(void) {
#ifdef POINTS_HOST_TEST
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)(t.tv_nsec / 1000000);
#else
    return ticks_to_millisecs(gettime());
#endif
}

/* ---------------------------------------------------------------- partes puras */
static int slug_ok(const char *s) {
    size_t n = s ? strlen(s) : 0; if (!n || n > 40) return 0;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-') return 0;
    return 1;
}
static int id_ok(const char *s) {   /* id de desafio: UUID / numero (va en la URL) */
    size_t n = s ? strlen(s) : 0; if (!n || n > 63) return 0;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '-' && s[i] != '_') return 0;
    return 1;
}
/* Todo valor de puntos pasa por aca: (long) de un double fuera de rango (o NaN) es indefinido en PPC de 32 bits. */
static long clamp_points(double d) {
    if (!(d > 0.0)) return 0;                 /* negativo, 0 y NaN */
    if (d >= 2000000000.0) return 2000000000L;
    return (long)d;
}
static int put_url(char *out, size_t cap, int n) {
    if (n <= 0 || (size_t)n >= cap) { out[0] = 0; return 0; }
    return 1;
}
int points_url_settings(const char *slug, char *out, size_t cap) {
    if (!out || !cap) return 0;
    out[0] = 0; if (!slug_ok(slug)) return 0;
    return put_url(out, cap, snprintf(out, cap, "%s/api/v2/channels/%s/channel-points/channel-settings", POINTS_KICK_URL, slug));
}
int points_url_balance(const char *slug, char *out, size_t cap) {
    if (!out || !cap) return 0;
    out[0] = 0; if (!slug_ok(slug)) return 0;
    return put_url(out, cap, snprintf(out, cap, "%s/api/v2/channels/%s/points", POINTS_KICK_URL, slug));
}
int points_url_challenges(char *out, size_t cap) {
    if (!out || !cap) return 0;
    return put_url(out, cap, snprintf(out, cap, "%s/api/v1/gamification/challenges", POINTS_WEB_URL));
}
int points_url_claim(const char *id, char *out, size_t cap) {
    if (!out || !cap) return 0;
    out[0] = 0; if (!id_ok(id)) return 0;
    return put_url(out, cap, snprintf(out, cap, "%s/api/v1/gamification/challenges/%s/claim", POINTS_WEB_URL, id));
}
/* un nivel del objeto, NULL si falta o es null */
static const char *obj(const char *o, const char *k) {
    if (!o) return NULL;
    o = jws(o); if (!o || *o != '{') return NULL;
    const char *v = jget(o, k);
    if (!v || jis_null(v)) return NULL;
    return jws(v);
}
static const char *doc_of(const char *json) {
    const char *p = json ? jws(json) : NULL;
    return p && *p == '{' ? p : NULL;
}
static int is_num(const char *v) { return v && (isdigit((unsigned char)*v) || (*v == '-' && isdigit((unsigned char)v[1]))); }
static int str_eq(const char *v, const char *s) {   /* v apunta a un string JSON */
    size_t n = strlen(s);
    return v && *v == '"' && !strncmp(v + 1, s, n) && v[1 + n] == '"';
}
int points_parse_settings(const char *json, int *enabled) {
    if (enabled) *enabled = -1;
    const char *v = obj(obj(doc_of(json), "data"), "channel_points_enabled");
    if (!v) return 0;
    if (!strncmp(v, "true", 4)) { if (enabled) *enabled = 1; return 1; }
    if (!strncmp(v, "false", 5)) { if (enabled) *enabled = 0; return 1; }
    return 0;
}
int points_parse_balance(const char *json, long *balance) {
    if (balance) *balance = -1;
    const char *d = doc_of(json);
    const char *v = obj(obj(d, "data"), "points");
    if (!is_num(v)) return 0;
    if (balance) *balance = clamp_points(strtod(v, NULL));
    return 1;
}
static void id_of(const char *v, char *out, int cap) {   /* id como string o como numero */
    out[0] = 0;
    if (!v) return;
    if (*v == '"') jstr(v, out, cap);
    else if (isdigit((unsigned char)*v)) { int i = 0; while (i < cap - 1 && isdigit((unsigned char)v[i])) { out[i] = v[i]; i++; } out[i] = 0; }
    if (!id_ok(out)) out[0] = 0;
}
int points_parse_challenges(const char *json, pts_chal_t *o) {
    if (!o) return 0;
    memset(o, 0, sizeof(*o));
    const char *arr = obj(doc_of(json), "data");
    if (!arr || *arr != '[') return 0;
    for (const char *e = jarr_first(arr); e; e = jarr_next(e)) {
        e = jws(e);
        if (!e || *e != '{') continue;
        o->total++;
        if (o->claimable || !str_eq(obj(e, "status"), "claimable")) continue;
        char id[64]; id_of(obj(e, "id"), id, sizeof(id));
        if (!id[0]) continue;
        snprintf(o->id, sizeof(o->id), "%s", id);
        const char *nm = obj(e, "name");
        if (nm && *nm == '"') jstr(nm, o->name, sizeof(o->name));
        o->claimable = 1;
        if (o->total > 64) break;
    }
    return 1;
}
int points_parse_claim(const char *json, char *name, int namesz, char *code, int codesz) {
    if (name && namesz) name[0] = 0;
    if (code && codesz) code[0] = 0;
    const char *doc = doc_of(json);
    if (!doc) return -1;
    const char *d = obj(doc, "data");
    if (d && *d == '{' && (obj(d, "winner") || obj(d, "reveal_type"))) {
        const char *nm = obj(obj(d, "winner"), "name");
        if (nm && *nm == '"' && name && namesz) jstr(nm, name, namesz);
        return 1;
    }
    /* errores de Kick: {"message":"..."}, {"error":"..."} o {"data":{"type":"Forbidden"}} */
    const char *m = obj(doc, "message");
    if (!m || *m != '"') m = obj(doc, "error");
    if (!m || *m != '"') m = obj(d, "type");
    if (m && *m == '"') { if (code && codesz) jstr(m, code, codesz); return 0; }
    return -1;
}

/* ---------------------------------------------------------------- hilo */
enum { PK_SETTINGS = 1, PK_BALANCE, PK_CHAL, PK_CLAIM };
typedef struct { char data[8192]; size_t n; } preply;
static struct {
    int kind, gen; long http;
    char url[200], h_auth[700];
    preply r;
} job;
static volatile int jb_done = 1, jb_cancel;
static int th_have, jb_gen, jb_killed;
static uint64_t jb_started;
static void *jb_stack;      /* pila del hilo: una sola reserva, reutilizada */
static int jb_stack_allocs; /* pruebas de host: cuantas veces se reservo (debe ser 1) */
#ifdef POINTS_HOST_TEST
static pthread_t jb_th;
#else
static lwp_t jb_th = LWP_THREAD_NULL;
#endif
static size_t pts_write(char *p, size_t s, size_t n, void *u) {
    preply *r = u; size_t k = s * n;
    if (k >= sizeof(r->data) - r->n) return 0;
    memcpy(r->data + r->n, p, k); r->n += k; r->data[r->n] = 0; return k;
}
typedef struct { uint64_t deadline; } pctl;
static int pts_progress(void *u, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
    (void)a; (void)b; (void)c; (void)d;
    const pctl *k = u;
    if (jb_cancel) return 1;
    return pts_millis() >= k->deadline ? 1 : 0;
}
static void *jb_main(void *a) {
    (void)a;
    job.http = 0;
    if (sh_net_ready()) {
        CURL *c = curl_easy_init();
        if (c) {
            char err[CURL_ERROR_SIZE];
            sh_curl_common(c, err);
            curl_easy_setopt(c, CURLOPT_URL, job.url);
            curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
#ifdef POINTS_HOST_TEST
            curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "HTTP");
#else
            curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "HTTPS");
            curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "HTTPS");
#endif
            curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
            curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
            curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
            if (job.kind == PK_CLAIM) curl_easy_setopt(c, CURLOPT_POSTFIELDS, "{}");
            else curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
            curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, pts_write);
            curl_easy_setopt(c, CURLOPT_WRITEDATA, &job.r);
            pctl ctl; ctl.deadline = pts_millis() + PTS_REQ_MS;
            curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, pts_progress);
            curl_easy_setopt(c, CURLOPT_XFERINFODATA, &ctl);
            struct curl_slist *h = NULL;
            h = curl_slist_append(h, job.h_auth);
            h = curl_slist_append(h, "Accept: application/json");
            h = curl_slist_append(h, "Origin: https://kick.com");
            h = curl_slist_append(h, "Referer: https://kick.com/");
            if (job.kind == PK_CLAIM) h = curl_slist_append(h, "Content-Type: application/json");
            curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
            CURLcode rc = curl_easy_perform(c);
            long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
            curl_slist_free_all(h); curl_easy_cleanup(c);
            job.http = rc == CURLE_OK ? code : 0;
        }
    }
    memset(job.h_auth, 0, sizeof(job.h_auth));
    jb_done = 1;
    return NULL;
}
static void jb_kill(void) {
#ifndef POINTS_HOST_TEST
    if (th_have && !jb_done && jb_th != LWP_THREAD_NULL) guard_kill_socks(jb_th);
#endif
    jb_killed = 1;
}
static void jb_reap(void) {   /* solo con el hilo ya terminado */
    if (!th_have) return;
#ifdef POINTS_HOST_TEST
    pthread_join(jb_th, NULL);
#else
    LWP_JoinThread(jb_th, NULL); jb_th = LWP_THREAD_NULL;
#endif
    th_have = 0;
}
static int jb_launch(int kind, const char *url) {
    if (th_have) return 0;
    const char *tok = tvlink_token();
    if (!tok || !tok[0] || strlen(tok) > 600 || !url || !url[0] || strlen(url) >= sizeof(job.url)) return 0;
    memset(&job.r, 0, sizeof(job.r));
    job.kind = kind; job.gen = jb_gen; job.http = 0;
    snprintf(job.url, sizeof(job.url), "%s", url);
    snprintf(job.h_auth, sizeof(job.h_auth), "Authorization: Bearer %s", tok);
    jb_cancel = 0; jb_done = 0; jb_killed = 0; jb_started = pts_millis();
#ifdef POINTS_HOST_TEST
    int ok;
    if (!jb_stack) { if (posix_memalign(&jb_stack, 64, PTS_STACK) != 0) jb_stack = NULL; else jb_stack_allocs++; }
    pthread_attr_t at; pthread_attr_init(&at);
    if (jb_stack) pthread_attr_setstack(&at, jb_stack, PTS_STACK);
    ok = pthread_create(&jb_th, &at, jb_main, NULL) == 0;
    pthread_attr_destroy(&at);
#else
    if (!jb_stack) { jb_stack = kickwii_mem2_alloc(PTS_STACK, 32); if (jb_stack) jb_stack_allocs++; }
    /* con pila propia el hilo no pide 128 KB al heap vivo; sin ella (MEM2 agotada) libogc la reserva como antes */
    int ok = LWP_CreateThread(&jb_th, jb_main, NULL, jb_stack, PTS_STACK, PTS_PRIO) >= 0;
    if (!ok) jb_th = LWP_THREAD_NULL;
#endif
    if (!ok) { memset(job.h_auth, 0, sizeof(job.h_auth)); jb_done = 1; return 0; }   /* nunca en el hilo principal: se reintenta despues */
    th_have = 1;
    return 1;
}

/* ---------------------------------------------------------------- estado */
static char p_slug[48];
static int p_en = -2;                 /* -2 sin preguntar, -1 desconocido (ajustes no disponibles), 0 apagados, 1 activos */
static int p_have_bal, p_bal_dead;    /* p_bal_dead: 404 / JSON raro en este canal -> no se pide mas el saldo */
static long p_bal = -1;
static pts_chal_t p_chal;
static int p_have_chal, p_claiming, p_want_claim;
static char p_claim_id[64];
static uint64_t p_next_bal, p_next_chal;
static char p_toast[160];
/* 401/403 valen para el token: no se insiste con ese token hasta que cambie (se guarda un hash, nunca el token) */
static unsigned p_bal_dead_tok, p_chal_dead_tok;
static int p_log_bal, p_log_chal, p_log_set;   /* un aviso en el log por canal y tipo */

static unsigned tok_hash(void) {
    const char *t = tvlink_token(); unsigned h = 5381;
    if (!t) return 0;
    while (*t) h = h * 33u + (unsigned char)*t++;
    return h ? h : 1;
}
static void p_abort(void) {
    jb_gen++; jb_cancel = 1;
    if (th_have && jb_done) jb_reap();
    else if (th_have) jb_kill();
}
void points_set_channel(const char *slug) {
    p_abort();
    p_en = -2; p_have_bal = p_bal_dead = 0; p_bal = -1;
    memset(&p_chal, 0, sizeof(p_chal)); p_have_chal = 0;
    p_claiming = p_want_claim = 0; p_claim_id[0] = 0; p_toast[0] = 0;
    p_log_bal = p_log_chal = p_log_set = 0;
    p_slug[0] = 0;
    if (slug_ok(slug)) snprintf(p_slug, sizeof(p_slug), "%s", slug);
    p_next_bal = pts_millis() + PTS_FIRST_MS;
    p_next_chal = p_next_bal + 1500;
}
void points_stop(void) { points_set_channel(NULL); }
static int bal_blocked(void) { return p_bal_dead || p_en == 0 || (p_bal_dead_tok && p_bal_dead_tok == tok_hash()); }
static int chal_blocked(void) { return p_chal_dead_tok && p_chal_dead_tok == tok_hash(); }
int  points_visible(void) { return p_slug[0] && p_have_bal && p_en != 0 && !bal_blocked(); }
long points_balance(void) { return p_bal; }
int  points_claimable(void) { return p_slug[0] && p_have_chal && p_chal.claimable && p_chal.id[0] && !p_claiming && !chal_blocked(); }
int  points_claiming(void) { return p_slug[0] && p_claiming; }
int  points_claim(void) {
    if (!points_claimable()) return 0;
    snprintf(p_claim_id, sizeof(p_claim_id), "%s", p_chal.id);
    p_claiming = 1; p_want_claim = 1;
    return 1;
}
const char *points_take_toast(void) {
    static char out[160];
    if (!p_toast[0]) return NULL;
    snprintf(out, sizeof(out), "%s", p_toast); p_toast[0] = 0;
    return out;
}
static int http_dead(long http) { return http == 401 || http == 403 || http == 404; }
static void apply_settings(long http, const char *data) {
    int en = -1;
    if (http == 200 && points_parse_settings(data, &en)) {
        p_en = en;
        if (!en) dlog("puntos: %s no tiene puntos de canal", p_slug);
        return;
    }
    p_en = -1;   /* sin dato: se prueba igual el saldo (si falla, se oculta) */
    if (!p_log_set) { p_log_set = 1; dlog("puntos: ajustes del canal no disponibles (HTTP %ld)", http); }
}
static void apply_balance(long http, const char *data, uint64_t now) {
    long b;
    if (http == 200 && points_parse_balance(data, &b)) {
        if (!p_have_bal || b != p_bal) dlog("puntos: %s saldo=%ld", p_slug, b);
        p_bal = b; p_have_bal = 1; p_log_bal = 0;
        p_next_bal = now + PTS_POLL_MS;
        return;
    }
    if (http == 401 || http == 403) p_bal_dead_tok = tok_hash();
    else if (http == 404 || http == 200) p_bal_dead = 1;   /* canal sin puntos o respuesta con otra forma */
    if (http_dead(http) || http == 200) p_have_bal = 0;     /* se oculta; con errores de red se deja el ultimo saldo */
    if (!p_log_bal) { p_log_bal = 1; dlog("puntos: saldo no disponible (HTTP %ld%s)", http, http == 200 ? ", JSON inesperado" : ""); }
    p_next_bal = now + PTS_RETRY_MS;
}
static void apply_chal(long http, const char *data, uint64_t now) {
    pts_chal_t c;
    if (http == 200 && points_parse_challenges(data, &c)) {
        if (!p_have_chal || c.claimable != p_chal.claimable || strcmp(c.id, p_chal.id))
            dlog("puntos: recompensas=%d reclamable=%s", c.total, c.claimable ? "si" : "no");
        p_chal = c; p_have_chal = 1; p_log_chal = 0;
        p_next_chal = now + PTS_CHAL_MS;
        return;
    }
    if (http_dead(http) || http == 200) { p_chal_dead_tok = tok_hash(); p_have_chal = 0; memset(&p_chal, 0, sizeof(p_chal)); }
    if (!p_log_chal) { p_log_chal = 1; dlog("puntos: recompensas no disponibles (HTTP %ld%s)", http, http == 200 ? ", JSON inesperado" : ""); }
    p_next_chal = now + PTS_RETRY_MS;
}
static void apply_claim(long http, const char *data, uint64_t now) {
    char name[64] = "", code[96] = "";
    int rc = (http == 200 || http == 201) ? points_parse_claim(data, name, sizeof(name), code, sizeof(code)) : -1;
    if (rc != 1 && http >= 400 && http < 500 && points_parse_claim(data, name, sizeof(name), code, sizeof(code)) == 0) rc = 0;
    p_claiming = 0;
    p_chal.claimable = 0; p_chal.id[0] = 0;   /* reclamada o ya no vale: la proxima consulta dice si hay otra */
    if (rc == 1) {
        if (name[0]) snprintf(p_toast, sizeof(p_toast), T("Recompensa reclamada: %s"), name);
        else snprintf(p_toast, sizeof(p_toast), "%s", T("Recompensa diaria reclamada"));
        dlog("puntos: recompensa reclamada (%s)", name[0] ? name : "?");
    } else if (rc == 0 && code[0]) {
        snprintf(p_toast, sizeof(p_toast), T("No se pudo reclamar la recompensa (%s)"), code);
        dlog("puntos: recompensa rechazada (HTTP %ld): %s", http, code);
    } else {
        snprintf(p_toast, sizeof(p_toast), T("No se pudo reclamar la recompensa (HTTP %ld)"), http);
        dlog("puntos: recompensa sin respuesta valida (HTTP %ld)", http);
    }
    if (http == 401 || http == 403) p_chal_dead_tok = tok_hash();   /* sin boton hasta que cambie la cuenta; nunca tvlink_rejected() */
    p_next_bal = now + PTS_AFTER_CLAIM_MS;    /* se refrescan saldo y desafios */
    p_next_chal = now + PTS_AFTER_CLAIM_MS + 500;
}
void points_tick(int active) {
    uint64_t now = pts_millis();
    if (th_have && !jb_done && !jb_killed && now - jb_started >= PTS_STUCK_MS) { jb_cancel = 1; jb_kill(); }
    if (th_have && jb_done) {
        int live = job.gen == jb_gen, kind = job.kind; long http = job.http;
        jb_reap();
        if (live) {
            if (kind == PK_CLAIM) apply_claim(http, job.r.data, now);
            else if (kind == PK_SETTINGS) apply_settings(http, job.r.data);
            else if (kind == PK_BALANCE) apply_balance(http, job.r.data, now);
            else apply_chal(http, job.r.data, now);
        }
        memset(&job.r, 0, sizeof(job.r));
    }
    if (!active || !p_slug[0]) {   /* VOD / clip / sin Cuenta TV: nada en pantalla ni pedidos nuevos */
        if (p_claiming && !th_have) { p_claiming = 0; p_want_claim = 0; }
        return;
    }
    if (th_have) return;
    char url[200];
    if (p_want_claim) {
        p_want_claim = 0;
        if (points_url_claim(p_claim_id, url, sizeof(url)) && jb_launch(PK_CLAIM, url)) return;
        p_claiming = 0;
        snprintf(p_toast, sizeof(p_toast), "%s", T("No se pudo reclamar ahora; reintentá en unos segundos"));
        return;
    }
    if (tp_net_low()) return;
    if (now >= p_next_bal && !bal_blocked()) {
        int kind = p_en == -2 ? PK_SETTINGS : PK_BALANCE;
        int ok = kind == PK_SETTINGS ? points_url_settings(p_slug, url, sizeof(url)) : points_url_balance(p_slug, url, sizeof(url));
        if (ok && jb_launch(kind, url)) return;
        p_next_bal = now + PTS_RETRY_MS;
    }
    if (now >= p_next_chal && !chal_blocked()) {
        if (points_url_challenges(url, sizeof(url)) && jb_launch(PK_CHAL, url)) return;
        p_next_chal = now + PTS_RETRY_MS;
    }
}
