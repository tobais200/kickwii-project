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
    snprintf(info, sizeof(info), "%s", T("Escaneá el QR con la cámara del teléfono y aprobalo en la app de Kick"));
    return 1;
}

/* nombre de la cuenta; 1 ok, 0 token rechazado, -1 sin respuesta */
static int whoami(const char *t, char *name, int nsz) {
    char ha[700]; sh_resp_t r;
    snprintf(ha, sizeof(ha), "Authorization: Bearer %s", t);
    const char *hdr[] = { ha, "Accept: application/json", NULL };
    sh_request("GET", "https://kick.com/api/v1/user", hdr, NULL, NULL, &r);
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
    int ok = whoami(tok, name, sizeof(name));
    if (ok == 0) { tvlink_rejected(); return 0; }
    if (ok > 0 && strcmp(name, who)) { snprintf(who, sizeof(who), "%s", name); save(); }
    return ok;
}

int tvlink_poll(void) {
    if (!linking) return 0;
    u64 n = now_ms();
    if (n - started > TL_LIFE_MS) { linking = 0; snprintf(info, sizeof(info), "%s", T("Código vencido: pulsá Nuevo código")); return -1; }
    if (n < next_poll) return 0;
    next_poll = n + TL_POLL_MS;
    char u[200], body[48]; sh_resp_t r;
    snprintf(u, sizeof(u), "https://kick.com/api/tv/link/authenticate/%s", uuid);
    snprintf(body, sizeof(body), "{\"key\":\"%s\"}", code);
    static const char *hdr[] = { "Content-Type: application/json", "Accept: application/json", NULL };
    sh_request("POST", u, hdr, body, NULL, &r);
    char t[600] = "";
    if (r.code == 200 && r.data) {
        const char *v = jget(jws(r.data), "token");
        if (!v) v = jpath(jws(r.data), "data.token");
        if (v) jstr(v, t, sizeof(t));
    }
    long c = r.code;
    sh_resp_free(&r);
    if (!t[0]) {
        /* 403 "Invalid setup UUID and Key" = todavia no se aprobo en el telefono */
        if (c != 403 && c != 0) snprintf(info, sizeof(info), T("Kick respondió HTTP %ld; sigo esperando..."), c);
        return 0;
    }
    linking = 0;
    if (!safe_token(t)) { snprintf(info, sizeof(info), "%s", T("Kick devolvió un token raro; probá de nuevo")); return -1; }
    char name[64];
    int ok = whoami(t, name, sizeof(name));
    if (ok == 0) { memset(t, 0, sizeof(t)); snprintf(info, sizeof(info), "%s", T("Kick no aceptó la sesión; probá de nuevo")); return -1; }
    snprintf(tok, sizeof(tok), "%s", t); memset(t, 0, sizeof(t));
    snprintf(who, sizeof(who), "%s", ok > 0 ? name : "");
    save();
    dlog("tvlink: cuenta vinculada (%s)", who[0] ? who : "?");
    snprintf(info, sizeof(info), T("Cuenta vinculada: %s"), who[0] ? who : "?");
    return 1;
}
