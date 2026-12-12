/* tvlink.c - ver tvlink.h. El token es privado: vive solo en kick-tv-session.txt (SD/USB/NAND). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include "tv.h"
#include "tvlink.h"
#include "dlog.h"

#define TL_FILE "kick-tv-session.txt"
#define TL_LIFE_MS (10 * 60 * 1000)   /* el codigo vale 10 minutos, como en la app de TV */
#define TL_POLL_MS 3000

static char tok[600], who[64], uuid[40], code[8], url[160], info[160];
static u64 started, next_poll;
static int linking;

/* ---- v1.7: pedidos a Kick en un hilo propio (la UI nunca espera a la red) ----
 * El hilo solo lee/escribe 'job'; todo lo demas (tok, who, info, linking) lo toca unicamente el hilo de la UI,
 * que recoge el resultado cuando tl_done=1. tl_cancel corta el pedido en curso (sh_request_bg_m lo mira en cada
 * paso de progreso de curl); el hilo terminado se recoge con LWP_JoinThread, sin esperar nunca. */
enum { JOB_POLL = 1, JOB_CHECK };
enum { JR_WAIT, JR_TOKEN, JR_BADTOKEN, JR_CHECK };
static struct { int kind, gen, res, ok; long http; char uuid[40], code[8], t[600], name[64]; } job;
static lwp_t tl_th = LWP_THREAD_NULL;
static volatile int tl_done = 1, tl_cancel;
static int tl_gen;   /* sube cada vez que el resultado en vuelo deja de valer (nuevo codigo, salir, desvincular) */
static int whoami(const char *t, char *name, int nsz, const volatile int *cancel);
static int safe_token(const char *s);

static int tl_reap(void) {   /* 1 si no queda hilo; 0 si sigue corriendo (no espera) */
    if (tl_th == LWP_THREAD_NULL) return 1;
    if (!tl_done) return 0;
    LWP_JoinThread(tl_th, NULL);
    tl_th = LWP_THREAD_NULL;
    return 1;
}
static void *tl_thread(void *a) {
    (void)a;
    if (job.kind == JOB_POLL) {
        char u[200], body[48]; sh_resp_t r;
        snprintf(u, sizeof(u), "https://kick.com/api/tv/link/authenticate/%s", job.uuid);
        snprintf(body, sizeof(body), "{\"key\":\"%s\"}", job.code);
        static const char *hdr[] = { "Content-Type: application/json", "Accept: application/json", NULL };
        sh_request_bg_m("POST", u, hdr, body, &r, &tl_cancel);
        job.t[0] = 0;
        if (r.code == 200 && r.data) {
            const char *v = jget(jws(r.data), "token");
            if (!v) v = jpath(jws(r.data), "data.token");
            if (v) jstr(v, job.t, sizeof(job.t));
        }
        job.http = r.code;
        sh_resp_free(&r);
        if (!job.t[0]) job.res = JR_WAIT;
        else if (!safe_token(job.t)) job.res = JR_BADTOKEN;
        else { job.res = JR_TOKEN; job.ok = whoami(job.t, job.name, sizeof(job.name), &tl_cancel); }
    } else {
        job.res = JR_CHECK;
        job.ok = whoami(job.t, job.name, sizeof(job.name), &tl_cancel);
    }
    tl_done = 1;
    return NULL;
}
static int tl_start(int kind, const char *tk) {   /* 1 si lo lanzo; 0 si todavia hay un hilo viejo o no pudo */
    if (!tl_reap()) return 0;
    memset(&job, 0, sizeof(job));
    job.kind = kind; job.gen = tl_gen;
    if (kind == JOB_POLL) { snprintf(job.uuid, sizeof(job.uuid), "%s", uuid); snprintf(job.code, sizeof(job.code), "%s", code); }
    else snprintf(job.t, sizeof(job.t), "%s", tk);
    tl_cancel = 0; tl_done = 0;
    if (LWP_CreateThread(&tl_th, tl_thread, NULL, NULL, 128 * 1024, 48) < 0) {
        tl_th = LWP_THREAD_NULL; tl_done = 1;
        memset(&job, 0, sizeof(job));
        return 0;
    }
    return 1;
}
static void tl_abort(void) {   /* el resultado en vuelo ya no sirve: se corta y se descarta, sin esperar */
    tl_gen++; tl_cancel = 1;
    tl_reap();
}
void tvlink_cancel(void) { tl_abort(); }

static u64 now_ms(void) { return ticks_to_millisecs(gettime()); }
static int safe_token(const char *s) {
    size_t n = strlen(s);
    if (n < 8 || n >= sizeof(tok)) return 0;
    for (size_t i = 0; i < n; i++) if ((unsigned char)s[i] < 33 || (unsigned char)s[i] > 126 || s[i] == '\t') return 0;
    return 1;
}
static int safe_name(const char *s) {
    size_t n = strlen(s);
    if (!n || n >= sizeof(who)) return 0;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-') return 0;
    return 1;
}
static void save(void) {
    char line[700];
    snprintf(line, sizeof(line), "%s\t%s", tok, who);
    if (sh_cfg_write(TL_FILE, tok[0] ? line : "-") < 0) snprintf(info, sizeof(info), "%s", T("No se pudo guardar la cuenta en la SD; vale hasta salir."));
    memset(line, 0, sizeof(line));
}

void tvlink_init(void) {
    char b[1024];
    tok[0] = who[0] = 0; linking = 0;
    snprintf(info, sizeof(info), "%s", T("Sin cuenta vinculada"));
    if (!sh_cfg_read(TL_FILE, b, sizeof(b))) return;
    char *tab = strchr(b, '\t');
    if (tab) { *tab++ = 0; if (safe_name(tab)) snprintf(who, sizeof(who), "%s", tab); }
    if (safe_token(b)) snprintf(tok, sizeof(tok), "%s", b);
    else who[0] = 0;
    memset(b, 0, sizeof(b));
    if (tok[0]) snprintf(info, sizeof(info), T("Cuenta vinculada: %s"), who[0] ? who : "?");
}
int tvlink_ready(void) { return tok[0] != 0; }
const char *tvlink_token(void) { return tok[0] ? tok : NULL; }
const char *tvlink_name(void) { return who; }
const char *tvlink_status(void) { return info; }
const char *tvlink_url(void) { return linking ? url : ""; }
const char *tvlink_code(void) { return linking ? code : ""; }

void tvlink_logout(void) {
    tl_abort();
    memset(tok, 0, sizeof(tok)); who[0] = 0; linking = 0;
    save();
    snprintf(info, sizeof(info), "%s", T("Cuenta desvinculada de esta Wii"));
}
void tvlink_rejected(void) {
    if (!tok[0]) return;
    dlog("tvlink: Kick rechazo el token, se borra la cuenta vinculada");
    tvlink_logout();
    snprintf(info, sizeof(info), "%s", T("Kick cerró la sesión de la Wii: vinculá la cuenta otra vez"));
}

int tvlink_begin(void) {
    unsigned char b[22];
    tl_abort();   /* un pedido del codigo anterior ya no vale */
    u64 t = gettime();
    srand((unsigned)(t ^ (t >> 32)) ^ (unsigned)rand());
    for (int i = 0; i < (int)sizeof(b); i++) b[i] = (unsigned char)(rand() >> 7) ^ (unsigned char)(gettime() >> (i % 8));
    b[6] = (b[6] & 0x0f) | 0x40; b[8] = (b[8] & 0x3f) | 0x80;   /* UUID v4 */
    snprintf(uuid, sizeof(uuid), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    /* codigo de 6 digitos (100000..999999), como en la app de TV de Kick */
    unsigned val = ((unsigned)b[16] << 24) | ((unsigned)b[17] << 16) | ((unsigned)b[18] << 8) | b[19];
    snprintf(code, sizeof(code), "%u", 100000u + (val % 900000u));
    snprintf(url, sizeof(url), "https://kick.com/tv/login?uuid=%s&code=%s", uuid, code);
    started = now_ms(); next_poll = started + TL_POLL_MS; linking = 1;
    snprintf(info, sizeof(info), "%s", T("Abrí el QR con la app oficial de Kick del teléfono (no con el navegador) y aprobalo"));
    return 1;
}

/* nombre de la cuenta; 1 ok, 0 token rechazado, -1 sin respuesta */
static int whoami(const char *t, char *name, int nsz, const volatile int *cancel) {
    char ha[700]; sh_resp_t r;
    snprintf(ha, sizeof(ha), "Authorization: Bearer %s", t);
    const char *hdr[] = { ha, "Accept: application/json", NULL };
    if (cancel) sh_request_bg_m("GET", "https://kick.com/api/v1/user", hdr, NULL, &r, cancel);   /* hilo: sin UI */
    else sh_request("GET", "https://kick.com/api/v1/user", hdr, NULL, NULL, &r);
    memset(ha, 0, sizeof(ha));
    name[0] = 0;
    if (r.code == 200 && r.data) {
        const char *u = jget(jws(r.data), "username");
        if (!u) u = jpath(jws(r.data), "data.username");
        if (u) jstr(u, name, nsz);
    }
    long c = r.code;
    sh_resp_free(&r);
    if (name[0] && safe_name(name)) return 1;
    name[0] = 0;
    /* Kick contesta 200 {} a un token que no vale */
    return (c == 200 || c == 401 || c == 403) ? 0 : -1;
}

/* Kick no da 401 al pedir el video con un token vencido (contesta como anonimo), asi que antes de
 * decir "no estas suscrito" se confirma que la sesion sigue viva. */
int tvlink_check(void) {
    if (!tok[0]) return 0;
    char name[64];
    tl_reap();
    int ok = whoami(tok, name, sizeof(name), NULL);
    if (ok == 0) { tvlink_rejected(); return 0; }
    if (ok > 0 && strcmp(name, who)) { snprintf(who, sizeof(who), "%s", name); save(); }
    return ok;
}

void tvlink_check_async(void) {
    if (!tok[0]) return;
    tl_start(JOB_CHECK, tok);
}

/* Recoge el resultado del hilo (si ya termino) y lanza el pedido siguiente cuando toca. Nunca espera a la red. */
int tvlink_poll(void) {
    u64 n = now_ms();
    if (tl_th != LWP_THREAD_NULL && tl_done) {
        int stale = job.gen != tl_gen;
        tl_reap();
        if (stale) memset(&job, 0, sizeof(job));   /* nuevo codigo, salida o desvinculado mientras tanto */
        else {
            int kind = job.kind, res = job.res, ok = job.ok;
            long c = job.http;
            char t[600], name[64];
            snprintf(t, sizeof(t), "%s", job.t); snprintf(name, sizeof(name), "%s", job.name);
            memset(&job, 0, sizeof(job));
            next_poll = n + TL_POLL_MS;
            int ret = 0;
            if (kind == JOB_CHECK) {
                if (ok == 0) { tvlink_rejected(); ret = 2; }
                else if (ok > 0 && strcmp(name, who)) { snprintf(who, sizeof(who), "%s", name); save(); }
            } else if (linking) {
                if (res == JR_WAIT) {
                    /* 403 "Invalid setup UUID and Key" = todavia no se aprobo en el telefono */
                    if (c != 403 && c != 0) snprintf(info, sizeof(info), T("Kick respondió HTTP %ld; sigo esperando..."), c);
                } else {
                    linking = 0;
                    if (res == JR_BADTOKEN) { snprintf(info, sizeof(info), "%s", T("Kick devolvió un token raro; probá de nuevo")); ret = -1; }
                    else if (ok == 0) { snprintf(info, sizeof(info), "%s", T("Kick no aceptó la sesión; probá de nuevo")); ret = -1; }
                    else {
                        snprintf(tok, sizeof(tok), "%s", t);
                        snprintf(who, sizeof(who), "%s", ok > 0 ? name : "");
                        save();
                        dlog("tvlink: cuenta vinculada (%s)", who[0] ? who : "?");
                        snprintf(info, sizeof(info), T("Cuenta vinculada: %s"), who[0] ? who : "?");
                        ret = 1;
                    }
                }
            }
            memset(t, 0, sizeof(t));
            if (ret) return ret;
        }
    }
    if (!linking) return 0;
    if (n - started > TL_LIFE_MS) { linking = 0; tl_abort(); snprintf(info, sizeof(info), "%s", T("Código vencido: pulsá Nuevo código")); return -1; }
    if (n < next_poll) return 0;
    next_poll = n + TL_POLL_MS;
    tl_start(JOB_POLL, NULL);   /* si el hilo anterior sigue cortandose, se reintenta en 3 s */
    return 0;
}
