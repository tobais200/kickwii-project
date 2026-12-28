/*
 * kickapi.c - KickWii: modelo de datos y los dos "backends":
 *   1) servidor companion en la LAN (recomendado): JSON compacto, miniaturas RGB,
 *      video por HTTP plano (proxy 360p) o transcodificado (270p) -> menos trabajo para la Wii
 *   2) directo a kick.com (sin PC): API web publica, HTTPS en la Wii, sin miniaturas
 * Solo lectura de datos publicos. Cada pedido lo dispara una accion del usuario.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <gccore.h>
#include "tv.h"
#include "tvlink.h"
#include "catalog.h"
#include "dlog.h"
#include <curl/curl.h>

char k_server[128] = "";
int  k_server_ok = 0;
int k_chat_on=1;
int  k_play_mode = PM_PROXY;
int  k_lang = 0;
int  ui_lang_explicit = 0;   /* interface language chosen by the user (or loaded from SD/USB) */
/* Stream (broadcast) language filter. Not the interface language (see i18n.c). */
const char *k_langs[] = { "es", "all", "en", "pt", "fr", "de", "it", "nl", "ja", "ko", "zh" };
static const char *k_lang_native[] = { "Espa\xc3\xb1ol", NULL, "English", "Portugu\xc3\xaas", "Fran\xc3\xa7" "ais", "Deutsch", "Italiano", "Nederlands", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", "\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4", "\xe4\xb8\xad\xe6\x96\x87" };
const char *k_lang_name(int i) {
    if (i < 0 || i >= (int)(sizeof(k_langs) / sizeof(k_langs[0]))) i = 0;
    return k_lang_native[i] ? k_lang_native[i] : T("Todos");
}
/* First run (no idioma.txt yet): follow the interface language. */
void k_lang_default_from_ui(void) {
    switch (ui_lang) {
    case LANG_ES: k_lang = 0; break;
    case LANG_PT: k_lang = 3; break;
    case LANG_FR: k_lang = 4; break;
    case LANG_DE: k_lang = 5; break;
    case LANG_IT: k_lang = 6; break;
    case LANG_NL: k_lang = 7; break;
    case LANG_JA: k_lang = 8; break;
    case LANG_KO: k_lang = 9; break;
    case LANG_ZH: case LANG_ZT: k_lang = 10; break;
    default:      k_lang = 2; break;   /* English */
    }
}
int  k_nlangs = sizeof(k_langs) / sizeof(k_langs[0]);
_Static_assert(sizeof(k_langs) == sizeof(k_lang_native), "language tables must match");
int  k_show_mature = 0;
int k_chat_font = 0;
int  k_last_mock = 0;
char k_notice[200] = "";
const char *pm_name(int i) {
    static const char *const n[PM_N] = { N_("Proxy 360p"), N_("Transcodificado 270p"), N_("Directo (HTTPS)") };
    return T(n[(i >= 0 && i < PM_N) ? i : 0]);
}

/* ------------------------------------------------------------------ listas */
void klist_clear(klist_t *l) { free(l->v); l->v = NULL; l->n = l->cap = 0; }
kstream_t *klist_add(klist_t *l) {
    if (l->n >= l->cap) {
        int nc = l->cap ? l->cap * 2 : 32;
        kstream_t *nv = realloc(l->v, nc * sizeof(kstream_t));
        if (!nv) return NULL;
        l->v = nv; l->cap = nc;
    }
    kstream_t *s = &l->v[l->n++];
    memset(s, 0, sizeof(*s));
    s->live = -1;
    return s;
}

int kick_is_gambling(const char *name, const char *slug) {
    static const char *bad[] = { "slot", "casino", "gambl", "poker", "roulette", "ruleta", "blackjack",
                                 "betting", "apuesta", "plinko", "crash", "dice", "baccarat", "sportsbook", NULL };
    char a[96]; int i, k;
    for (k = 0; k < 2; k++) {
        const char *s = k ? slug : name;
        if (!s) continue;
        snprintf(a, sizeof(a), "%s", s);
        for (i = 0; a[i]; i++) a[i] = tolower((unsigned char)a[i]);
        for (i = 0; bad[i]; i++) if (strstr(a, bad[i])) return 1;
    }
    return 0;
}

void kstream_style(kstream_t *s) {
    static const u32 pal[] = { 0x1F7A0A, 0x1565C0, 0x6A1B9A, 0xC62828, 0x00838F, 0xEF6C00, 0x4527A0, 0xAD1457, 0x558B2F, 0x283593 };
    unsigned h = 5381; const char *p;
    for (p = s->slug; *p; p++) h = h * 33 + (unsigned char)*p;
    s->color = pal[h % 10];
    const char *n = s->name[0] ? s->name : s->slug;
    int o = 0;
    for (p = n; *p && o < 2; p++) if (isalnum((unsigned char)*p)) s->shortn[o++] = toupper((unsigned char)*p);
    s->shortn[o] = 0;
    if (!o) snprintf(s->shortn, sizeof(s->shortn), "?");
}

static int is_true(const char *v) { char b[8] = ""; if (!v) return 0; v = jws(v); if (*v == 't') return 1; jstr(v, b, sizeof(b)); return !strcmp(b, "true") || !strcmp(b, "1"); }
static void jcopy(const char *obj, const char *key, char *out, int sz) {
    const char *v = obj ? jget(obj, key) : NULL;
    out[0] = 0;
    if (v && !jis_null(v)) jstr(v, out, sz);
}
static int valid_slug(const char *s) {
    int i;
    if (!s[0] || strlen(s) > 40) return 0;
    for (i = 0; s[i]; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-') return 0;
    return 1;
}

/* ------------------------------------------------------------------ ajustes en la SD */
void cfg_load(void) {
    char b[160];
    if (sh_cfg_read("aspecto.txt", b, sizeof(b))) gfx_set_aspect(!strcmp(b,"4:3")?1:!strcmp(b,"16:9")?2:0);
    if (sh_cfg_read("server.txt", b, sizeof(b))) {
        if (strncmp(b, "http://", 7) && strncmp(b, "https://", 8)) snprintf(k_server, sizeof(k_server), "http://%s", b);
        else snprintf(k_server, sizeof(k_server), "%s", b);
        int n = strlen(k_server);
        while (n > 0 && k_server[n - 1] == '/') k_server[--n] = 0;
        if (!strcmp(k_server, "http://") || !strcasecmp(b, "directo")) k_server[0] = 0;
    }
    if(sh_cfg_read("chat.txt",b,sizeof(b)))k_chat_on=strcmp(b,"no")!=0;
    if (sh_cfg_read("modo.txt", b, sizeof(b))) {
        if (!strcmp(b, "transcode")) k_play_mode = PM_TRANSCODE;
        else if (!strcmp(b, "direct")) k_play_mode = PM_DIRECT;
        else k_play_mode = PM_PROXY;
    }
    if (sh_cfg_read("idioma-interfaz.txt", b, sizeof(b))) {
        int l = lang_from_code(b);
        if (l >= 0) { i18n_set(l); ui_lang_explicit = 1; }
    }
    if (!sh_cfg_read("idioma.txt", b, sizeof(b))) k_lang_default_from_ui();   /* no saved stream language: follow the interface language */
    else {
        int i;
        for (i = 0; i < k_nlangs; i++) if (!strcmp(b, k_langs[i])) k_lang = i;
    }
    if (sh_cfg_read("filtro.txt", b, sizeof(b))) k_show_mature = !strcmp(b, "mostrar-todo");
    if (sh_cfg_read("chat-letra.txt", b, sizeof(b))) k_chat_font = !strcmp(b, "grande") ? 2 : !strcmp(b, "mediana") ? 1 : 0;
}
void cfg_save(void) {
    if (k_play_mode < 0 || k_play_mode >= PM_N) k_play_mode = PM_PROXY;
    sh_cfg_write("aspecto.txt", gfx_aspect_mode()==1?"4:3":gfx_aspect_mode()==2?"16:9":"auto");
    if (k_lang < 0 || k_lang >= k_nlangs) k_lang = 0;
    static const char *pm[PM_N] = { "proxy", "transcode", "direct" };
    sh_cfg_write("chat.txt",k_chat_on?"si":"no");
    sh_cfg_write("server.txt", k_server[0] ? k_server : "directo");
    sh_cfg_write("modo.txt", pm[k_play_mode]);
    sh_cfg_write("idioma.txt", k_langs[k_lang]);
    if (ui_lang_explicit) sh_cfg_write("idioma-interfaz.txt", lang_code(ui_lang));
    sh_cfg_write("filtro.txt", k_show_mature ? "mostrar-todo" : "ocultar-18-y-apuestas");
    sh_cfg_write("chat-letra.txt", k_chat_font == 2 ? "grande" : k_chat_font == 1 ? "mediana" : "pequena");
}

/* ------------------------------------------------------------------ HTTP */
static int kget_impl(const char *url, sh_resp_t *r, char *err, int esz, int bg, const volatile int *cancel) {
    static const char *const al[LANG_COUNT] = { "Accept-Language: en-US,en;q=0.9", "Accept-Language: es-AR,es;q=0.9", "Accept-Language: fr-FR,fr;q=0.9", "Accept-Language: de-DE,de;q=0.9", "Accept-Language: it-IT,it;q=0.9", "Accept-Language: nl-NL,nl;q=0.9", "Accept-Language: pt-BR,pt;q=0.9", "Accept-Language: ja-JP,ja;q=0.9", "Accept-Language: zh-CN,zh;q=0.9", "Accept-Language: zh-TW,zh;q=0.9", "Accept-Language: ko-KR,ko;q=0.9" };
    const char *hdr[] = { al[ui_lang], NULL };
    int srv = k_server[0] && !strncmp(url, k_server, strlen(k_server));
    if(bg) sh_request_bg(url,hdr,r,cancel); else sh_request("GET", url, hdr, NULL, NULL, r);
    if (r->res != 0) {
        if (srv) snprintf(err, esz, T("No se pudo conectar al servidor %s (%s). Revis\xc3\xa1 la IP en Ajustes."), k_server, r->err);
        else snprintf(err, esz, T("Error de red: %s (revis\xc3\xa1 Internet y la fecha/hora de la Wii)"), r->err);
        return 0;
    }
    if (r->code == 404) { snprintf(err, esz, T("No existe ese canal.")); return 0; }
    if (r->code == 429) { snprintf(err, esz, T("Demasiados pedidos: esper\xc3\xa1 unos segundos.")); return 0; }
    if (r->code == 403 || r->code == 503) { snprintf(err, esz, T("kick.com rechaz\xc3\xb3 la conexi\xc3\xb3n (HTTP %ld, Cloudflare). Us\xc3\xa1 el servidor companion."), r->code); return 0; }
    if (r->code < 200 || r->code >= 300) {
        char m[120] = "";
        if (r->data && *jws(r->data) == '{') jcopy(jws(r->data), "error", m, sizeof(m));
        snprintf(err, esz, T("%s respondi\xc3\xb3 HTTP %ld. %s"), srv ? T("El servidor") : "kick.com", r->code, m);
        return 0;
    }
    if (!r->data || (*jws(r->data) != '{' && *jws(r->data) != '[')) { snprintf(err, esz, T("Respuesta inesperada (no es JSON).")); return 0; }
    return 1;
}

/* v1.6: refresco de la tira Eventos en segundo plano. El hilo que corre kw_events_bg() hace todos sus pedidos como "background"
 * (sin in_poll() ni pantalla de espera, cancelables); el resto de los hilos sigue igual. */
static volatile lwp_t ev_bg_th = LWP_THREAD_NULL; static const volatile int *ev_bg_cancel = NULL;
static int kget(const char *url,sh_resp_t *r,char *err,int esz) {
    if (ev_bg_th != LWP_THREAD_NULL && ev_bg_th == LWP_GetSelf()) return kget_impl(url,r,err,esz,1,ev_bg_cancel);
    return kget_impl(url,r,err,esz,0,NULL);
}

int kw_health(char *err, int esz) {
    char url[200];
    sh_resp_t r;
    k_server_ok = 0;
    if (!k_server[0]) { snprintf(err, esz, T("Sin servidor: modo directo a kick.com.")); return 0; }
    snprintf(url, sizeof(url), "%s/wii/health", k_server);
    if (!kget(url, &r, err, esz)) { sh_resp_free(&r); return 0; }
    k_server_ok = is_true(jget(jws(r.data), "ok"));
    if (!k_server_ok) snprintf(err, esz, T("El servidor respondi\xc3\xb3 algo raro."));
    sh_resp_free(&r);
    return k_server_ok;
}

/* ------------------------------------------------------------------ lista en vivo */
static void parse_compact(const char *e, kstream_t *s) {
    const char *v;
    s->channel_id=(unsigned long)jnum(jget(e,"channel_id"));s->chatroom_id=(unsigned long)jnum(jget(e,"chatroom_id"));
    jcopy(e, "slug", s->slug, sizeof(s->slug));
    jcopy(e, "name", s->name, sizeof(s->name));
    jcopy(e, "title", s->title, sizeof(s->title));
    jcopy(e, "category", s->cat, sizeof(s->cat));
    jcopy(e, "lang", s->lang, sizeof(s->lang));
    jcopy(e, "start_time", s->start, sizeof(s->start));
    jcopy(e, "thumb_rgb", s->thumb, sizeof(s->thumb));
    jcopy(e, "avatar_rgb", s->avatar, sizeof(s->avatar));
    jcopy(e, "banner_rgb", s->banner, sizeof(s->banner));
    jcopy(e, "bio", s->bio, sizeof(s->bio));
    if ((v = jget(e, "viewers"))) s->viewers = (int)jnum(v);
    if ((v = jget(e, "followers"))) s->followers = (int)jnum(v);
    s->verified = is_true(jget(e, "verified"));
    s->mature = is_true(jget(e, "mature"));
    s->gambling = is_true(jget(e, "gambling"));
    s->mock = is_true(jget(e, "mock"));
    v = jget(e, "live");
    s->live = v ? is_true(v) : 1;
    if (!s->name[0]) snprintf(s->name, sizeof(s->name), "%s", s->slug);
    kstream_style(s);
}

/* Select a published small srcset URL without inventing CDN variants. */
static void small_thumb(const char *obj, char *out, int sz) {
    char set[3072]; jcopy(obj, "src", out, sz); jcopy(obj, "srcset", set, sizeof(set));
    if(!out[0])jcopy(obj,"url",out,sz);
    if(!set[0])jcopy(obj,"responsive",set,sizeof(set));
    int best = 0x7fffffff;
    char *save = NULL, *item = strtok_r(set, ",", &save);
    while (item) {
        char url[768]; int width = 0;
        if (sscanf(item, " %767s %dw", url, &width) == 2 && width > 0 && width < best && !strncmp(url, "https://", 8)) {
            best = width; snprintf(out, sz, "%s", url);
        }
        item = strtok_r(NULL, ",", &save);
    }
}

static void parse_kick_live(const char *e, kstream_t *s) {
    const char *ch = jget(e, "channel"), *cat = jget(e, "category"), *v;
    char cs[64] = "";
    jcopy(ch, "slug", s->slug, sizeof(s->slug));
    jcopy(ch, "username", s->name, sizeof(s->name));
    jcopy(e, "title", s->title, sizeof(s->title));
    jcopy(cat, "name", s->cat, sizeof(s->cat));
    jcopy(cat, "slug", cs, sizeof(cs));
    s->catid = (unsigned long)jnum(jget(cat, "id"));
    jcopy(e, "language", s->lang, sizeof(s->lang));
    jcopy(e, "start_time", s->start, sizeof(s->start));
    small_thumb(jget(e, "thumbnail"), s->thumb, sizeof(s->thumb));
    jcopy(ch, "profile_pic", s->avatar, sizeof(s->avatar));
    if ((v = jget(e, "viewer_count"))) s->viewers = (int)jnum(v);
    s->mature = is_true(jget(e, "is_mature"));
    s->gambling = kick_is_gambling(s->cat, cs);
    s->live = 1;
    if (!s->name[0]) snprintf(s->name, sizeof(s->name), "%s", s->slug);
    kstream_style(s);
}

/* Category art comes from the existing read-only search response, not guessed CDN paths. */
static char cat_names[16][80],cat_images[16][768];static int cat_n;
static int category_art(const char *name,const char *slug,char *out,int size) {
    int i;out[0]=0;if(!name[0]||k_server[0])return 0;
    for(i=0;i<cat_n;i++)if(!strcmp(name,cat_names[i])) {snprintf(out,size,"%s",cat_images[i]);return 1;}
    char url[512],err[160];char *esc=sh_urlencode(name);sh_resp_t r;
    snprintf(url,sizeof(url),"https://kick.com/api/search?searched_word=%s",esc);free(esc);
    if(!kget(url,&r,err,sizeof(err))) {sh_resp_free(&r);return -1;}
    const char *cats=jget(jws(r.data),"categories"),*c;int no_variant=1;
    for(c=cats?jarr_first(cats):NULL;c;c=jarr_next(c)) {
        char cn[80];jcopy(c,"name",cn,sizeof(cn));
        if(!strcasecmp(name,cn)) {const char *b=jget(c,"banner");char set[32];jcopy(b,"srcset",set,sizeof(set));no_variant=!set[0];small_thumb(b,out,size);break;}
    }
    sh_resp_free(&r);
    /* Some search responses publish a nonexistent /conversion/*.webp (HTTP 403).
       The existing channel response also publishes the ORIGINAL JPEG URL. */
    if(no_variant && valid_slug(slug)) {
        snprintf(url,sizeof(url),"https://kick.com/api/v2/channels/%s",slug);
        if(kget(url,&r,err,sizeof(err))) {
            const char *recent=jget(jws(r.data),"recent_categories");
            for(c=recent?jarr_first(recent):NULL;c;c=jarr_next(c)) {
                char cn[80];jcopy(c,"name",cn,sizeof(cn));
                if(!strcasecmp(name,cn)) {small_thumb(jget(c,"banner"),out,size);break;}
            }
        }
        sh_resp_free(&r);
    }
    if(cat_n<16) {snprintf(cat_names[cat_n],sizeof(cat_names[0]),"%s",name);snprintf(cat_images[cat_n],sizeof(cat_images[0]),"%s",out);cat_n++;}
    return 1;
}
static int live_impl(unsigned long category_id, char *after, int asz, klist_t *out, int *more, char *err, int esz) {
    char url[512];
    sh_resp_t r;
    const char *d, *arr, *e;
    int n = 0;
    *more = 0;
    k_notice[0] = 0;
    char *ea = sh_urlencode(after);
    if (category_id) {
        char lp[24]="";
        if(k_lang != 1) snprintf(lp,sizeof(lp),"&language=%s",k_langs[k_lang]);
        snprintf(url,sizeof(url),"https://web.kick.com/api/v1/livestreams?limit=24&sort=viewer_count_desc&category_id=%lu%s%s%s",category_id,lp,after[0]?"&after=":"",ea);
    } else if (k_server[0])
        snprintf(url, sizeof(url), "%s/wii/live?limit=24&lang=%s&tw=224&th=126%s%s", k_server, k_langs[k_lang], after[0] ? "&after=" : "", ea);
    else {
        char lp[24] = "";
        if (k_lang != 1) snprintf(lp, sizeof(lp), "&language=%s", k_langs[k_lang]);   /* 1 = todos */
        snprintf(url, sizeof(url), "https://web.kick.com/api/v1/livestreams?limit=24&sort=viewer_count_desc%s%s%s",
                 lp, after[0] ? "&after=" : "", ea);
    }
    free(ea);
    if (!kget(url, &r, err, esz)) { sh_resp_free(&r); return -1; }
    d = jws(r.data);
    if (k_server[0] && !category_id) {
        char src[16] = "";
        jcopy(d, "source", src, sizeof(src));
        k_last_mock = strcmp(src, "kick") != 0;
        jcopy(d, "notice", k_notice, sizeof(k_notice));
        jcopy(d, "next", after, asz);
        arr = jget(d, "items");
        for (e = arr ? jarr_first(arr) : NULL; e; e = jarr_next(e)) {
            kstream_t *s = klist_add(out);
            if (!s) break;
            parse_compact(e, s);
            if (!s->slug[0]) { out->n--; continue; }
            n++;
        }
    } else {
        k_last_mock = 0;
        jcopy(jpath(d, "data.pagination"), "next_cursor", after, asz);
        arr = jpath(d, "data.livestreams");
        for (e = arr ? jarr_first(arr) : NULL; e; e = jarr_next(e)) {
            if(category_id && (unsigned long)jnum(jpath(e,"category.id"))!=category_id) continue;
            char slug[48]; jcopy(jget(e,"channel"),"slug",slug,sizeof(slug));
            int di; for(di=0;di<out->n;di++)if(!strcmp(out->v[di].slug,slug))break;
            if(di<out->n)continue; /* live ranking may move between cursor pages */
            kstream_t *s = klist_add(out);
            if (!s) {snprintf(err,esz,T("Sin memoria al cargar directos."));sh_resp_free(&r);return -1;}
            parse_kick_live(e, s);
            if (!s->slug[0]) { out->n--; continue; }
            n++;
        }
    }
    *more = after[0] != 0 && n > 0;
    sh_resp_free(&r);
    int ci;for(ci=0;!category_id && ci<out->n;ci++) {
        if(category_art(out->v[ci].cat,out->v[ci].slug,out->v[ci].catart,sizeof(out->v[ci].catart))<0)break;
    }
    return n;
}

int kw_live(char *after,int asz,klist_t *out,int *more,char *err,int esz) {
    return live_impl(0,after,asz,out,more,err,esz);
}
int kw_category_live(unsigned long id,char *after,int asz,klist_t *out,int *more,char *err,int esz) {
    return live_impl(id,after,asz,out,more,err,esz);
}
/* Native public category response: names, parent groups, mature flag, actual
 * viewer totals, and published small cover URLs. Never invent CDN variants. */
int kw_categories_page(int page,kc_category *out,int cap,kc_page *meta,char *err,int esz,const volatile int *cancel) {
    char url[256]; sh_resp_t r; int n=0;
    memset(meta,0,sizeof(*meta));
    snprintf(url,sizeof(url),"https://kick.com/api/v1/subcategories?limit=32&page=%d",page);
    if(!kget_impl(url,&r,err,esz,1,cancel)) {
        meta->retryable=r.res==CURLE_OPERATION_TIMEDOUT || r.res==CURLE_COULDNT_CONNECT ||
            r.res==CURLE_COULDNT_RESOLVE_HOST || r.res==CURLE_SEND_ERROR || r.res==CURLE_RECV_ERROR || r.res==CURLE_GOT_NOTHING;
        sh_resp_free(&r);return -1;
    }
    const char *d=jws(r.data),*arr=jget(d,"data"),*e;
    meta->page=(int)jnum(jget(d,"current_page"));meta->last=(int)jnum(jget(d,"last_page"));
    meta->total=(int)jnum(jget(d,"total"));
    for(e=arr?jarr_first(arr):NULL;e && n<cap;e=jarr_next(e)) {
        kc_category c;memset(&c,0,sizeof(c));const char *group=jget(e,"category");
        c.id=(unsigned long)jnum(jget(e,"id"));c.group_id=(unsigned long)jnum(jget(group,"id"));
        jcopy(e,"name",c.name,sizeof(c.name));jcopy(e,"slug",c.slug,sizeof(c.slug));
        jcopy(group,"name",c.group,sizeof(c.group));
        c.viewers=(int)jnum(jget(e,"viewers"));if(c.viewers<0)c.viewers=0;
        char group_slug[48];jcopy(group,"slug",group_slug,sizeof(group_slug));
        /* Prefer authoritative parent metadata: "Crash Bandicoot" is a game,
         * not the legacy keyword "crash" gambling category. */
        c.gambling=c.group_id ? !strcasecmp(group_slug,"gambling") : kick_is_gambling(c.name,c.slug);
        c.mature=is_true(jget(e,"is_mature")) || c.gambling;
        small_thumb(jget(e,"banner"),c.art,sizeof(c.art));
        if(c.id && c.name[0])out[n++]=c;
    }
    sh_resp_free(&r);
    if(!meta->page || !arr) {snprintf(err,esz,T("Respuesta de categorías no reconocida."));return -1;}
    return n;
}

/* ------------------------------------------------------------------ busqueda */
int kw_search(const char *q, klist_t *out, char *err, int esz) {
    char url[300];
    sh_resp_t r;
    const char *d, *arr, *e;
    int n = 0;
    char *eq = sh_urlencode(q);
    if (k_server[0]) snprintf(url, sizeof(url), "%s/wii/search?q=%s", k_server, eq);
    else snprintf(url, sizeof(url), "https://kick.com/api/search?searched_word=%s", eq);
    free(eq);
    if (!kget(url, &r, err, esz)) { sh_resp_free(&r); return -1; }
    d = jws(r.data);
    arr = jget(d, "channels");
    for (e = arr ? jarr_first(arr) : NULL; e && n < 30; e = jarr_next(e)) {
        kstream_t *s = klist_add(out);
        if (!s) break;
        if (k_server[0]) {
            parse_compact(e, s);
            jcopy(e, "avatar_rgb", s->avatar, sizeof(s->avatar));
        } else {
            const char *v;
            jcopy(e, "slug", s->slug, sizeof(s->slug));
            jcopy(jget(e, "user"), "username", s->name, sizeof(s->name));
            jcopy(jget(e,"user"),"profile_pic",s->avatar,sizeof(s->avatar));
            if(!s->avatar[0])jcopy(jget(e,"user"),"profilePic",s->avatar,sizeof(s->avatar));
            s->live = is_true(jget(e, "isLive"));
            if ((v = jget(e, "followersCount"))) s->followers = (int)jnum(v);
            s->verified = (v = jget(e, "verified")) && !jis_null(v);
            if (!s->name[0]) snprintf(s->name, sizeof(s->name), "%s", s->slug);
            kstream_style(s);
        }
        if (!s->slug[0]) { out->n--; continue; }
        snprintf(s->title, sizeof(s->title), "%s", s->live ? T("En vivo ahora") : T("Sin transmisi\xc3\xb3n"));
        n++;
    }
    /* en vivo primero */
    int i, j;
    for (i = 1; i < out->n; i++) for (j = i; j > 0 && out->v[j].live > out->v[j - 1].live; j--) {
        kstream_t t = out->v[j]; out->v[j] = out->v[j - 1]; out->v[j - 1] = t;
    }
    sh_resp_free(&r);
    return n;
}

/* ------------------------------------------------------------------ canal */
static void read_categories(const char *arr, kstream_t *s) {
    const char *c;
    for (c = jarr_first(arr); c; c = jarr_next(c)) {
        char nm[64] = "", sl[64] = "";
        jcopy(c, "name", nm, sizeof(nm));
        jcopy(c, "slug", sl, sizeof(sl));
        if (!s->cat[0]) snprintf(s->cat, sizeof(s->cat), "%s", nm);
        if (kick_is_gambling(nm, sl)) s->gambling = 1;
        if (is_true(jget(c, "is_mature"))) s->mature = 1;
    }
}

/* forma de kick.com/api/v2/channels/{slug} (el companion /api/channels/ responde igual) */
int kick_parse_channel(const char *json, kstream_t *s, char *url, int usz) {
    const char *d = jws(json), *v, *ls;
    url[0] = 0;
    if (!d || *d != '{') return -1;
    jcopy(d, "slug", s->slug, sizeof(s->slug));
    jcopy(jget(d, "user"), "username", s->name, sizeof(s->name));
    jcopy(jget(d, "user"), "bio", s->bio, sizeof(s->bio));
    jcopy(jget(d, "user"), "profile_pic", s->avatar, sizeof(s->avatar));
    s->broadcaster_user_id=(unsigned long)jnum(jget(d,"user_id"));if(!s->broadcaster_user_id)s->broadcaster_user_id=(unsigned long)jnum(jpath(d,"user.id"));
    s->channel_id=(unsigned long)jnum(jget(d,"id"));s->chatroom_id=(unsigned long)jnum(jpath(d,"chatroom.id"));
    jcopy(d, "playback_url", url, usz);
    small_thumb(jget(d,"banner_image"),s->banner,sizeof(s->banner));
    if ((v = jget(d, "followers_count"))) s->followers = (int)jnum(v);
    s->verified = (v = jget(d, "verified")) && !jis_null(v) && *jws(v) != 'f';
    ls = jget(d, "livestream");
    s->live = 0;
    if (ls && !jis_null(ls)) {
        s->live = is_true(jget(ls, "is_live"));
        jcopy(ls, "session_title", s->title, sizeof(s->title));
        jcopy(jget(ls, "thumbnail"), "url", s->thumb, sizeof(s->thumb));
        jcopy(ls, "start_time", s->start, sizeof(s->start));
        if ((v = jget(ls, "viewer_count"))) s->viewers = (int)jnum(v);
        jcopy(ls, "language", s->lang, sizeof(s->lang));
        if (is_true(jget(ls, "is_mature"))) s->mature = 1;
        s->cat[0] = 0;
        if ((v = jget(ls, "categories"))) read_categories(v, s);
    }
    if(!s->live) {
        small_thumb(jget(d,"offline_banner_image"),s->thumb,sizeof(s->thumb));
        if(!s->thumb[0])snprintf(s->thumb,sizeof(s->thumb),"%s",s->banner);
    }
    const char *recent=jget(d,"recent_categories"),*rc;
    for(rc=recent?jarr_first(recent):NULL;rc;rc=jarr_next(rc)) {
        char name[80];jcopy(rc,"name",name,sizeof(name));
        if(!s->cat[0]||!strcmp(name,s->cat)) {small_thumb(jget(rc,"banner"),s->catart,sizeof(s->catart));break;}
    }
    if (!s->name[0]) snprintf(s->name, sizeof(s->name), "%s", s->slug);
    kstream_style(s);
    return s->live;
}

int kw_channel(const char *slug, kstream_t *s, char *err, int esz) {
    char url[300];
    sh_resp_t r;
    if (!valid_slug(slug)) { snprintf(err, esz, T("Nombre de canal inv\xc3\xa1lido: \"%s\"."), slug); return -1; }
    if (k_server[0]) snprintf(url, sizeof(url), "%s/wii/channel/%s", k_server, slug);
    else snprintf(url, sizeof(url), "https://kick.com/api/v2/channels/%s", slug);
    if (!kget(url, &r, err, esz)) { sh_resp_free(&r); return -1; }
    kstream_t keep = *s;
    memset(s, 0, sizeof(*s));
    if (k_server[0]) {
        const char *d = jws(r.data);
        parse_compact(d, s);
        s->live = is_true(jget(d, "live"));
    } else {
        static char pu[4096];
        kick_parse_channel(r.data, s, pu, sizeof(pu));
    }
    if (!s->slug[0]) snprintf(s->slug, sizeof(s->slug), "%s", slug);
    /* sin miniatura propia: conservar la de la tarjeta */
    if ((!s->thumb[0] || (!k_server[0] && s->live>0 && keep.thumb[0])) && !strcmp(keep.slug, s->slug)) snprintf(s->thumb, sizeof(s->thumb), "%s", keep.thumb);
    if (!s->avatar[0] && !strcmp(keep.slug, s->slug)) snprintf(s->avatar, sizeof(s->avatar), "%s", keep.avatar);
    if(!s->catart[0] && !strcmp(keep.slug,s->slug))snprintf(s->catart,sizeof(s->catart),"%s",keep.catart);
    kstream_style(s);
    sh_resp_free(&r);
    if(k_server[0]&&s->live&&(!s->channel_id||!s->chatroom_id||!s->broadcaster_user_id)) {
        /* Older companions already expose the full channel JSON at this route. */
        char ce[180];sh_resp_t cr;snprintf(url,sizeof(url),"%s/api/channels/%s",k_server,slug);
        if(kget(url,&cr,ce,sizeof(ce))){s->broadcaster_user_id=(unsigned long)jnum(jget(cr.data,"user_id"));if(!s->broadcaster_user_id)s->broadcaster_user_id=(unsigned long)jnum(jpath(cr.data,"user.id"));s->channel_id=(unsigned long)jnum(jget(cr.data,"id"));s->chatroom_id=(unsigned long)jnum(jpath(cr.data,"chatroom.id"));}
        sh_resp_free(&cr);
    }
    /* /channels may publish obsolete stream.kick.com URLs (403). The public
       /livestream response supplies current responsive images, even after search. */
    if(!k_server[0]&&s->live&&(!s->thumb[0]||strstr(s->thumb,"https://stream.kick.com/"))) {
        char ie[180];sh_resp_t ir;snprintf(url,sizeof(url),"https://kick.com/api/v2/channels/%s/livestream",slug);
        if(kget(url,&ir,ie,sizeof(ie))) {
            const char *d=jws(ir.data),*v=jget(d,"data");if(v&&!jis_null(v))d=v;
            char image[768];small_thumb(jget(d,"thumbnail"),image,sizeof(image));
            if(image[0])snprintf(s->thumb,sizeof(s->thumb),"%s",image);
        }
        sh_resp_free(&ir);
    }
    return s->live;
}

/* ------------------------------------------------------------------ video */
int kw_play_url(const kstream_t *s, char *url, int usz, char *refresh, int rsz, int *max_h, char *err, int esz) {
    static const char *pm[PM_N] = { "proxy", "transcode", "direct" };
    refresh[0] = 0;
    *max_h = 360;
    if (!s->live) { snprintf(err, esz, T("%s no est\xc3\xa1 transmitiendo ahora."), s->name); return 0; }
    if (!k_show_mature && (s->mature || s->gambling)) {
        snprintf(err, esz, T("Oculto por el filtro: %s. Se cambia en Ajustes."), s->gambling ? T("categor\xc3\xad" "a de apuestas/casino") : T("contenido +18"));
        return 0;
    }
    if (k_server[0]) {
        /* v1.3: proxy -> variants=1 (maestra con 360p + 160p hecha por el companion) y directo ->
           master=1 (la maestra de Kick): la Wii guarda la de 160p y puede bajar sola si no da.
           Un companion viejo ignora el parametro y responde como antes (sin bajada automatica). */
        snprintf(url, usz, "%s/play/%s.m3u8?mode=%s&max_h=360%s", k_server, s->slug, pm[k_play_mode],
                 k_play_mode == PM_PROXY ? "&variants=1" : k_play_mode == PM_DIRECT ? "&master=1" : "");
        /* en modo directo el token de Kick vence: se renueva pidiendo el canal al companion */
        if (k_play_mode == PM_DIRECT) snprintf(refresh, rsz, "%s/api/channels/%s", k_server, s->slug);
        return 1;
    }
    /* sin servidor: pedir playback_url a kick.com */
    char api[160];
    sh_resp_t r;
    kstream_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    snprintf(api, sizeof(api), "https://kick.com/api/v2/channels/%s", s->slug);
    if (!kget(api, &r, err, esz)) { sh_resp_free(&r); return 0; }
    int live = kick_parse_channel(r.data, &tmp, url, usz);
    sh_resp_free(&r);
    if (live != 1 || strncmp(url, "https://", 8)) { snprintf(err, esz, T("%s no est\xc3\xa1 transmitiendo ahora."), s->name); return 0; }
    snprintf(refresh, rsz, "%s", api);
    return 1;
}

/* ------------------------------------------------------------------ clips (v1.2) */
void kcliplist_clear(kcliplist_t *l) { free(l->v); memset(l, 0, sizeof(*l)); }
static kclip_t *kcliplist_add(kcliplist_t *l) {
    if (l->n >= l->cap) {
        int nc = l->cap ? l->cap * 2 : 24;
        kclip_t *nv = realloc(l->v, nc * sizeof(kclip_t));
        if (!nv) return NULL;
        l->v = nv; l->cap = nc;
    }
    kclip_t *c = &l->v[l->n++];
    memset(c, 0, sizeof(*c));
    return c;
}
/* VODs recientes del canal (Kick lista los ultimos ~20 directos): id -> maestra HLS,
   y metadatos de las emisiones pasadas para la fila/lista de VODs. */
#define KV_MAX 24
static struct {
    char slug[48];
    int n, vn, hidden; unsigned long cid;
    char id[KV_MAX][24];
    char src[KV_MAX][300];
    kvod_t vod[KV_MAX];
} kvods;
/* Kick 2026: v2 deja source vacio y el master antiguo responde 500.
   La lista jugable y el playback estan en web.kick.com/api/v1:
   GET /channels/<id>/videos  y  POST /stream/<ulid>/playback -> playback_url.vod */
static const char *const k_web_hdr[] = { "Origin: https://kick.com", "Referer: https://kick.com/", NULL };
static const char *const k_play_hdr[] = {
    "Content-Type: application/json", "Origin: https://kick.com", "Referer: https://kick.com/", NULL
};
static const char k_play_body[] =
    "{\"video_player\":{\"player\":{}},\"video_session\":{},\"user_session\":{\"non_personalised_ads\":true}}";

static unsigned long vod_channel_id(const char *slug) {
    char url[200], e2[8]; sh_resp_t r;
    snprintf(url, sizeof(url), "https://kick.com/api/v2/channels/%s", slug);
    if (!kget(url, &r, e2, sizeof(e2))) { sh_resp_free(&r); return 0; }
    unsigned long id = (unsigned long)jnum(jget(jws(r.data), "id"));
    sh_resp_free(&r);
    return id;
}
static int fill_vods_v1(unsigned long chan_id) {
    char url[240]; sh_resp_t r; const char *e;
    if (!chan_id) return 0;
    snprintf(url, sizeof(url), "https://web.kick.com/api/v1/channels/%lu/videos", chan_id);
    sh_request("GET", url, k_web_hdr, NULL, NULL, &r);
    if (!sh_ok(&r) || !r.data) { sh_resp_free(&r); return 0; }
    const char *d = jws(r.data), *arr = jget(d, "data");
    int n = 0, hidden = 0;
    kvod_t tmp[KV_MAX];
    memset(tmp, 0, sizeof(tmp));
    for (e = arr ? jarr_first(arr) : NULL; e; e = jarr_next(e)) {
        if (is_true(jget(e, "is_live"))) continue;
        int mature = is_true(jget(e, "is_mature"));
        if (mature && !k_show_mature) { hidden++; continue; }
        if (n >= KV_MAX) continue;
        kvod_t *o = &tmp[n];
        jcopy(e, "id", o->id, sizeof(o->id));
        jcopy(e, "title", o->title, sizeof(o->title));
        jcopy(e, "start_time", o->created, sizeof(o->created));
        if (!o->created[0]) jcopy(e, "end_time", o->created, sizeof(o->created));
        jcopy(e, "start_time", o->start, sizeof(o->start));   /* v1.6: origen del chat del VOD */
        if (!o->start[0]) snprintf(o->start, sizeof(o->start), "%s", o->created);
        jcopy(jget(e, "thumbnail"), "src", o->thumb, sizeof(o->thumb));
        if (o->thumb[0] && strncmp(o->thumb, "https://", 8)) o->thumb[0] = 0;
        { long long dur = jnum(jget(e, "duration")); if (dur > 100000) dur /= 1000; if (dur < 0) dur = 0; o->duration = (int)dur; }
        { const char *vv = jget(e, "viewer_count"); if (!vv) vv = jget(e, "views"); o->views = vv ? (int)jnum(vv) : 0; }
        o->mature = mature;
        { char st[24] = ""; jcopy(e, "status", st, sizeof(st));
          o->subonly = !strcmp(st, "sub_only");
          /* v1.7: con la cuenta vinculada se intenta; Kick decide si estas suscrito */
          o->playable = o->id[0] && (!strcmp(st, "public") || (o->subonly && tvlink_ready())); }
        if (!o->id[0] && !o->title[0]) continue;
        n++;
    }
    sh_resp_free(&r);
    if (!n && !hidden) return 0;
    memcpy(kvods.vod, tmp, sizeof(tmp[0]) * n);
    kvods.vn = n;
    kvods.hidden = hidden;
    return 1;
}
static int vod_playback_master(const char *id, int subonly, char **out, char *err, int esz) {
    char url[220], buf[4096] = "", ha[700]; sh_resp_t r;
    *out = NULL;
    if (!id || !id[0]) { snprintf(err, esz, "%s", T("Este VOD no se puede reproducir.")); return 0; }
    snprintf(url, sizeof(url), "https://web.kick.com/api/v1/stream/%s/playback", id);
    /* v1.7: con la cuenta vinculada el pedido va con su token (como la app de TV) */
    const char *tk = tvlink_token();
    if (tk) {
        snprintf(ha, sizeof(ha), "Authorization: Bearer %s", tk);
        const char *hdr[] = { k_play_hdr[0], k_play_hdr[1], k_play_hdr[2], ha, NULL };
        sh_request("POST", url, hdr, k_play_body, NULL, &r);
        memset(ha, 0, sizeof(ha));
        if (r.code == 401) { sh_resp_free(&r); tvlink_rejected(); sh_request("POST", url, k_play_hdr, k_play_body, NULL, &r); }
        else if (r.data) { char tier[40] = ""; const char *t = jpath(r.data, "user_session.viewer_tier"); if (t) jstr(t, tier, sizeof(tier)); dlog("vod %s: con cuenta, viewer_tier=%s", id, tier); }
    } else sh_request("POST", url, k_play_hdr, k_play_body, NULL, &r);
    if (!sh_ok(&r) || !r.data) { sh_resp_free(&r); snprintf(err, esz, "%s", T("Este VOD no se puede reproducir.")); return 0; }
    { const char *v = jpath(r.data, "playback_url.vod"); if (v) jstr(v, buf, sizeof(buf)); }
    sh_resp_free(&r);
    if (strncmp(buf, "https://", 8)) {
        if (subonly && tk && tvlink_check() == 0) tk = NULL;
        if (subonly) snprintf(err, esz, "%s", tk ? T("Este VOD es solo para suscriptores y tu cuenta no está suscrita al canal.") : T("Este VOD es solo para suscriptores. Vinculá tu cuenta de Kick en Cuenta para verlo."));
        else snprintf(err, esz, "%s", T("Este VOD no se puede reproducir."));
        return 0;
    }
    *out = strdup(buf);
    if (!*out) { snprintf(err, esz, T("Sin memoria.")); return 0; }
    return 1;
}

static int load_vods(const char *slug, char *err, int esz) {
    char url[200]; sh_resp_t r; const char *e;
    snprintf(url, sizeof(url), "https://kick.com/api/v2/channels/%s/videos", slug);
    kvods.n = kvods.vn = kvods.hidden = 0; snprintf(kvods.slug, sizeof(kvods.slug), "%s", slug);
    if (!kget(url, &r, err, esz)) { sh_resp_free(&r); return 0; }
    const char *d = jws(r.data);
    for (e = *d == '[' ? jarr_first(d) : NULL; e; e = jarr_next(e)) {
        const char *v = jget(e, "id"); char src[300], id[24];
        jcopy(e, "source", src, sizeof(src));
        id[0] = 0;
        if (v && *jws(v) == '"') jstr(v, id, sizeof(id));
        else if (v && !jis_null(v)) snprintf(id, sizeof(id), "%lld", jnum(v));
        if (id[0] && src[0] && !strncmp(src, "https://", 8) && kvods.n < KV_MAX) {
            snprintf(kvods.id[kvods.n], sizeof(kvods.id[0]), "%s", id);
            snprintf(kvods.src[kvods.n], sizeof(kvods.src[0]), "%s", src);
            kvods.n++;
        }
        /* el directo actual no es un VOD pasado */
        if (is_true(jget(e, "is_live"))) continue;
        const char *vid = jget(e, "video");
        if (is_true(jget(vid, "is_pruned")) || (jget(vid, "deleted_at") && !jis_null(jget(vid, "deleted_at")))) {
            /* se listan en gris si hay sitio; si no, se omiten */
        }
        int mature = is_true(jget(e, "is_mature"));
        if (mature && !k_show_mature) { kvods.hidden++; continue; }
        if (kvods.vn >= KV_MAX) continue;
        kvod_t *o = &kvods.vod[kvods.vn];
        memset(o, 0, sizeof(*o));
        snprintf(o->id, sizeof(o->id), "%s", id);
        jcopy(e, "session_title", o->title, sizeof(o->title));
        jcopy(e, "created_at", o->created, sizeof(o->created));
        jcopy(e, "start_time", o->start, sizeof(o->start));   /* v1.6: origen del chat del VOD */
        if (!o->created[0]) snprintf(o->created, sizeof(o->created), "%s", o->start);
        if (!o->start[0]) snprintf(o->start, sizeof(o->start), "%s", o->created);
        jcopy(jget(e, "thumbnail"), "src", o->thumb, sizeof(o->thumb));
        if (o->thumb[0] && strncmp(o->thumb, "https://", 8)) o->thumb[0] = 0;
        snprintf(o->src, sizeof(o->src), "%s", src);
        { long long dur = jnum(jget(e, "duration")); if (dur > 100000) dur /= 1000; if (dur < 0) dur = 0; o->duration = (int)dur; }
        { const char *vv = jget(e, "views"); if (!vv) vv = jget(e, "viewer_count"); o->views = vv ? (int)jnum(vv) : 0; }
        o->mature = mature;
        o->playable = src[0] && !strncmp(src, "https://", 8) &&
            !is_true(jget(vid, "is_pruned")) &&
            !(jget(vid, "deleted_at") && !jis_null(jget(vid, "deleted_at")));
        if (!o->id[0] && !o->title[0] && !o->src[0]) continue;
        kvods.vn++;
    }
    { unsigned long cid = 0; const char *e2;
      for (e2 = *d == '[' ? jarr_first(d) : NULL; e2 && !cid; e2 = jarr_next(e2))
          cid = (unsigned long)jnum(jget(e2, "channel_id"));
      sh_resp_free(&r);
      if (!cid) cid = vod_channel_id(slug);
      kvods.cid = cid;
      if (cid && fill_vods_v1(cid))
          dlog("vods %s: lista v1 (%d, id %lu)", slug, kvods.vn, cid);
      else
          dlog("vods %s: lista v2 (%d; source vacio => no jugables)", slug, kvods.vn);
    }
    return 1;
}
static const char *vod_source(const char *live_id) {
    int i; if (!live_id[0]) return NULL;
    for (i = 0; i < kvods.n; i++) if (!strcmp(kvods.id[i], live_id)) return kvods.src[i];
    return NULL;
}
int kw_vods(const char *slug, kvodlist_t *l, char *err, int esz) {
    if (!l) return -1;
    memset(l, 0, sizeof(*l));
    if (!valid_slug(slug)) { snprintf(err, esz, "%s", T("Este canal no tiene VODs.")); return -1; }
    if (strcmp(kvods.slug, slug) || (!kvods.n && !kvods.vn)) {
        if (!load_vods(slug, err, esz)) return -1;
    }
    memcpy(l->v, kvods.vod, sizeof(kvods.vod[0]) * kvods.vn);
    l->n = kvods.vn; l->hidden = kvods.hidden; l->cid = kvods.cid;
    snprintf(l->slug, sizeof(l->slug), "%s", slug);
    return l->n;
}
int kw_clips(const char *slug, int period, kcliplist_t *l, char *err, int esz) {
    static const char *tm[4] = { "day", "week", "month", "all" };
    char url[512]; sh_resp_t r; const char *e; int n = 0;
    if (!valid_slug(slug)) { snprintf(err, esz, "%s", T("Clip no disponible.")); return -1; }
    if (period < 0 || period > 3) period = 2;
    if (!l->cursor[0] || strcmp(kvods.slug, slug)) { char e2[160]; if (!load_vods(slug, e2, sizeof(e2))) dlog("clips: sin lista de VODs (%s)", e2); }
    char *ec = sh_urlencode(l->cursor);
    snprintf(url, sizeof(url), "https://kick.com/api/v2/channels/%s/clips?sort=view&time=%s%s%s", slug, tm[period], l->cursor[0] ? "&cursor=" : "", ec ? ec : "");
    free(ec);
    if (!kget(url, &r, err, esz)) { sh_resp_free(&r); return -1; }
    const char *d = jws(r.data), *arr = jget(d, "clips"), *nc = jget(d, "nextCursor");
    l->cursor[0] = 0; l->more = 0;
    if (nc && !jis_null(nc)) {
        /* nextCursor puede venir como objeto JSON: se reenvia tal cual (texto) */
        if (*jws(nc) == '"') jstr(nc, l->cursor, sizeof(l->cursor));
        else { const char *end = jskip(nc); int len = (int)(end - jws(nc)); if (len > 0 && len < (int)sizeof(l->cursor)) { memcpy(l->cursor, jws(nc), len); l->cursor[len] = 0; } }
        l->more = l->cursor[0] != 0;
    }
    for (e = arr ? jarr_first(arr) : NULL; e; e = jarr_next(e)) {
        int mature = is_true(jget(e, "is_mature"));
        if (mature && !k_show_mature) { l->hidden++; continue; }
        kclip_t *c = kcliplist_add(l);
        if (!c) break;
        const char *v;
        jcopy(e, "id", c->id, sizeof(c->id));
        v = jget(e, "livestream_id");
        if (v && *jws(v) == '"') jstr(v, c->live_id, sizeof(c->live_id)); else if (v && !jis_null(v)) snprintf(c->live_id, sizeof(c->live_id), "%lld", jnum(v));
        jcopy(e, "title", c->title, sizeof(c->title));
        jcopy(jget(e, "creator"), "username", c->creator, sizeof(c->creator));
        jcopy(jget(e, "category"), "name", c->cat, sizeof(c->cat));
        jcopy(e, "created_at", c->created, sizeof(c->created));
        jcopy(e, "video_url", c->url, sizeof(c->url));
        if (!c->url[0]) jcopy(e, "clip_url", c->url, sizeof(c->url));
        jcopy(e, "thumbnail_url", c->thumb, sizeof(c->thumb));
        /* las miniaturas viejas son PNG 1920x1080 de 1-2 MB: no se bajan */
        { int tl = strlen(c->thumb); if (tl < 5 || strcmp(c->thumb + tl - 5, ".webp") || strncmp(c->thumb, "https://", 8)) c->thumb[0] = 0; }
        v = jget(e, "views"); if (!v) v = jget(e, "view_count");
        c->views = v ? (int)jnum(v) : 0;
        c->duration = (int)jnum(jget(e, "duration"));
        c->mature = mature;
        c->playable = vod_source(c->live_id) && !strncmp(c->url, "https://clips.kick.com/", 23) ? 1 : 0;
        if (!c->id[0]) { l->n--; continue; }
        n++;
    }
    sh_resp_free(&r);
    return n;
}
static int get_text(const char *url, sh_resp_t *r, char *err, int esz) {
    sh_request("GET", url, NULL, NULL, NULL, r);
    if (r->res != 0) { snprintf(err, esz, T("Error de red: %s (revis\xc3\xa1 Internet y la fecha/hora de la Wii)"), r->err); return 0; }
    if (r->code == 401 || r->code == 403) { snprintf(err, esz, T("Kick denego el acceso al clip (%ld)."), r->code); return 0; }
    if (r->code < 200 || r->code >= 300 || !r->data || !strstr(r->data, "#EXTM3U")) { snprintf(err, esz, "%s", T("Clip no disponible.")); return 0; }
    return 1;
}
int kw_clip_playlist(const char *slug, const kclip_t *c, char **pl, char *err, int esz) {
    sh_resp_t r; char *p, *l; int i;
    static long long seg[512]; int nseg = 0;
    *pl = NULL;
    if (strcmp(kvods.slug, slug)) load_vods(slug, err, esz);
    const char *src = vod_source(c->live_id);
    if (!src || strncmp(c->url, "https://clips.kick.com/", 23)) { snprintf(err, esz, "%s", T("Clip solo 1080p (sin VOD): no se puede reproducir.")); return 0; }
    char master[300]; snprintf(master, sizeof(master), "%s", src);
    /* 1) numeros de segmento del clip (1080p, con EXT-X-BYTERANGE) */
    if (!get_text(c->url, &r, err, esz)) { sh_resp_free(&r); return 0; }
    p = r.data;
    while (p && *p) {
        l = p; p += strcspn(p, "\r\n"); if (*p) { *p++ = 0; while (*p == '\r' || *p == '\n') p++; }
        if (!l[0] || l[0] == '#') continue;
        const char *b = strrchr(l, '/'); b = b ? b + 1 : l;
        char *end; long long nn = strtoll(b, &end, 10);
        if (end == b || strncmp(end, ".ts", 3)) continue;
        if (nseg && seg[nseg - 1] == nn) continue;
        for (i = 0; i < nseg && seg[i] != nn; i++) ;
        if (i < nseg) continue;
        if (nseg < 512) seg[nseg++] = nn;
    }
    sh_resp_free(&r);
    if (!nseg) { snprintf(err, esz, "%s", T("Clip no disponible.")); return 0; }
    /* 2) variante <= 360p del VOD */
    if (!get_text(master, &r, err, esz)) { sh_resp_free(&r); snprintf(err, esz, "%s", T("Clip solo 1080p (sin VOD): no se puede reproducir.")); return 0; }
    char vuri[300] = ""; int best = -1, pend_h = -1;
    p = r.data;
    while (p && *p) {
        l = p; p += strcspn(p, "\r\n"); if (*p) { *p++ = 0; while (*p == '\r' || *p == '\n') p++; }
        if (!strncmp(l, "#EXT-X-STREAM-INF", 17)) { const char *q = strstr(l, "RESOLUTION="); int w = 0, h = 0; if (q) sscanf(q + 11, "%dx%d", &w, &h); pend_h = h; continue; }
        if (l[0] && l[0] != '#' && pend_h > 0) { if (pend_h <= 360 && pend_h > best) { best = pend_h; snprintf(vuri, sizeof(vuri), "%s", l); } pend_h = -1; }
    }
    sh_resp_free(&r);
    if (!vuri[0] || strstr(vuri, "://")) { snprintf(err, esz, "%s", T("Clip solo 1080p (sin VOD): no se puede reproducir.")); return 0; }
    /* base = carpeta de la maestra + carpeta de la variante */
    char base[600]; char *slash = strrchr(master, '/'); if (!slash) { snprintf(err, esz, "%s", T("Clip no disponible.")); return 0; }
    slash[1] = 0;
    char *vs = strrchr(vuri, '/'); if (vs) vs[1] = 0; else vuri[0] = 0;
    snprintf(base, sizeof(base), "%s%s", master, vuri);
    size_t cap = 160 + (size_t)nseg * (strlen(base) + 40);
    char *o = malloc(cap); if (!o) { snprintf(err, esz, T("Sin memoria.")); return 0; }
    int k = snprintf(o, cap, "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-TARGETDURATION:10\n#EXT-X-MEDIA-SEQUENCE:0\n");
    for (i = 0; i < nseg; i++) k += snprintf(o + k, cap - k, "#EXTINF:10.000,\n%s%lld.ts\n", base, seg[i]);
    snprintf(o + k, cap - k, "#EXT-X-ENDLIST\n");
    dlog("clip %s: %d segmentos 360p del VOD %s (%dp)", c->id, nseg, c->live_id, best);
    *pl = o;
    return 1;
}

static void abs_url(const char *base, const char *rel, char *out, int sz) {
    if (!rel || !rel[0]) { out[0] = 0; return; }
    if (!strncmp(rel, "https://", 8) || !strncmp(rel, "http://", 7)) { snprintf(out, sz, "%s", rel); return; }
    if (rel[0] == '/') {
        const char *s = strstr(base, "://"); s = s ? s + 3 : base;
        const char *sl = strchr(s, '/');
        int n = sl ? (int)(sl - base) : (int)strlen(base);
        snprintf(out, sz, "%.*s%s", n, base, rel);
        return;
    }
    char tmp[400]; snprintf(tmp, sizeof(tmp), "%s", base);
    char *cut = strrchr(tmp, '/'); if (cut) cut[1] = 0; else tmp[0] = 0;
    snprintf(out, sz, "%s%s", tmp, rel);
}
int kw_vod_variant(const kvod_t *v, char **url, char *err, int esz) {
    sh_resp_t r; char *p, *l, *master = NULL; char best_rel[300] = "", lo_rel[300] = ""; int best_h = -1, lo_h = -1, pend_h = -1, own = 0;
    *url = NULL;
    if (!v || !v->playable) {
        snprintf(err, esz, "%s", T("Este VOD no se puede reproducir.")); return 0;
    }
    if (v->src[0] && !strncmp(v->src, "https://", 8)) master = (char *)v->src;
    else if (!vod_playback_master(v->id, v->subonly, &master, err, esz)) return 0;
    else own = 1;
    if (!get_text(master, &r, err, esz)) { if (own) free(master); sh_resp_free(&r); snprintf(err, esz, "%s", T("Este VOD no se puede reproducir.")); return 0; }
    p = r.data;
    while (p && *p) {
        l = p; p += strcspn(p, "\r\n"); if (*p) { *p++ = 0; while (*p == '\r' || *p == '\n') p++; }
        if (!strncmp(l, "#EXT-X-STREAM-INF", 17)) {
            const char *q = strstr(l, "RESOLUTION="); int w = 0, h = 0;
            if (q) sscanf(q + 11, "%dx%d", &w, &h);
            pend_h = h; continue;
        }
        if (l[0] && l[0] != '#' && pend_h > 0) {
            if (pend_h <= 360 && pend_h > best_h) { best_h = pend_h; snprintf(best_rel, sizeof(best_rel), "%s", l); }
            if (pend_h <= 160 && pend_h > lo_h) { lo_h = pend_h; snprintf(lo_rel, sizeof(lo_rel), "%s", l); }
            pend_h = -1;
        }
    }
    sh_resp_free(&r);
    if (!best_rel[0]) { if (own) free(master); snprintf(err, esz, "%s", T("Este VOD no se puede reproducir.")); return 0; }
    char abs[400]; abs_url(master, best_rel, abs, sizeof(abs));
    if (own) free(master);
    if (strncmp(abs, "https://", 8)) { snprintf(err, esz, "%s", T("Este VOD no se puede reproducir.")); return 0; }
    *url = strdup(abs);
    if (!*url) { snprintf(err, esz, T("Sin memoria.")); return 0; }
    dlog("vod %s: variante %dp %s", v->id, best_h, abs);
    (void)lo_h; (void)lo_rel;
    return 1;
}

/* ------------------------------------------------------------------ eventos (Inicio)
 * kick.com/events usa web.kick.com/api/v1/events/browse: lista publica (sin login) de los
 * eventos con fase "live" / "pre" (proximos) / "post", titulo, organizador, banner y cuantos
 * directos tiene cada uno. Pesa ~230 KB (55 KB con gzip): se recorre una vez y solo se
 * guardan KEV_MAX + KEV_MAX eventos chicos (sin descripciones). El banner original es un PNG
 * de 1620x328 (hasta 800 KB): se pide achicado por el CDN de Kick (cdn-cgi/image, JPEG ~15 KB). */
static int ev_lang_ok(const char *e) {
    if (k_lang == 1) return 1;   /* todos los idiomas */
    const char *a = jget(e, "languages"), *x; const char *want = k_langs[k_lang]; int wl = strlen(want);
    for (x = a ? jarr_first(a) : NULL; x; x = jarr_next(x)) {
        char l[16]; jstr(x, l, sizeof l);
        if (!strncmp(l, want, wl) && (!l[wl] || l[wl] == '-')) return 1;
    }
    return 0;
}
/* imagen del evento achicada por el resizer de Kick (content.kick.com/cdn-cgi/image) en vez del original de
 * hasta 3840x2160: el banner ancho (1620x328) a 640 px -> 640x130 (~330 KB en RAM); el arte 16:9 a 480 px ->
 * 480x270 (~500 KB) */
static void ev_banner(const char *url, int width, char *out, int sz) {
    static const char host[] = "https://content.kick.com/";
    out[0] = 0;
    if (!strncmp(url, host, sizeof host - 1) && !strstr(url, "/cdn-cgi/") && strlen(url) < 200)
        snprintf(out, sz, "%scdn-cgi/image/width=%d,format=jpeg/%s", host, width, url + sizeof host - 1);
}
/* inserta ordenado; los del idioma elegido siempre antes que los demas */
static void ev_insert(kevlist_t *L, int *lm, const kevent_t *ev, int match, int (*before)(const kevent_t *, const kevent_t *)) {
    int i, pos = 0;
    if (match) { for (pos = 0; pos < lm[0] && before(&L->v[pos], ev); pos++); }
    else { for (pos = lm[0]; pos < L->n && before(&L->v[pos], ev); pos++); }
    if (pos >= KEV_MAX) return;
    int last = L->n < KEV_MAX ? L->n : KEV_MAX - 1;
    if (!match && pos > last) return;
    for (i = last; i > pos; i--) L->v[i] = L->v[i - 1];
    L->v[pos] = *ev;
    if (L->n < KEV_MAX) L->n++;
    if (match && lm[0] < KEV_MAX) lm[0]++;
}
/* primero los de la categoria Special Events (los "eventos especiales"), despues por directos/espectadores o por fecha */
static int ev_live_before(const kevent_t *a, const kevent_t *b) { return a->views >= b->views; }   /* v1.6: los de mas espectadores primero */
static int ev_pre_before(const kevent_t *a, const kevent_t *b) { return strcmp(a->start, b->start) <= 0; }   /* el que empieza antes primero */
/* directo principal de un evento en vivo: el organizador si esta en vivo; si no, el de mas espectadores solo
 * si duplica al segundo y tiene 50 o mas (si no, es un conjunto de directos sin uno claro: 0 = saltar).
 * El evento destacado por Kick (featured) se muestra igual: con el directo de mas espectadores. */
static char ev_av2[200], ev_av3[200];   /* avatares de otros participantes del ultimo ev_main_stream */
static int ev_main_stream(const kevent_t *ev, kstream_t *s, char *err, int esz) {
    char url[200]; sh_resp_t r; const char *arr, *e, *best = NULL, *org = NULL; int bv = -1, second = -1;
    if (!ev->id[0] || strchr(ev->id, '/') || strchr(ev->id, '?')) return 0;
    snprintf(url, sizeof url, "https://web.kick.com/api/v1/events/%s/streams?limit=24", ev->id);
    if (!kget(url, &r, err, esz)) { sh_resp_free(&r); return -1; }
    arr = jpath(jws(r.data), "data.streams");
    for (e = arr ? jarr_first(arr) : NULL; e; e = jarr_next(e)) {
        const char *ls = jget(e, "livestream"); char sl[48];
        if (!k_show_mature && is_true(jget(ls, "is_mature"))) continue;
        jcopy(jget(e, "channel"), "slug", sl, sizeof sl);
        if (!valid_slug(sl)) continue;
        int v = (int)jnum(jget(ls, "view_count"));
        if (!strcmp(sl, ev->org)) org = e;
        if (v > bv) { second = bv; bv = v; best = e; } else if (v > second) second = v;
    }
    const char *pick = org ? org : (best && (ev->featured || (bv >= 50 && bv >= 2 * (second > 0 ? second : 0))) ? best : NULL);
    ev_av2[0] = ev_av3[0] = 0;
    if (pick) {   /* otros participantes, en el orden de la API, para los avatares superpuestos */
        for (e = arr ? jarr_first(arr) : NULL; e; e = jarr_next(e)) {
            char sl[48], av[200];
            if (e == pick) continue;
            jcopy(jget(e, "channel"), "slug", sl, sizeof sl);
            if (!valid_slug(sl)) continue;
            jcopy(jget(e, "user"), "profile_picture_url", av, sizeof av);
            if (strncmp(av, "https://", 8)) continue;
            if (!ev_av2[0]) snprintf(ev_av2, sizeof ev_av2, "%s", av);
            else if (!ev_av3[0]) { snprintf(ev_av3, sizeof ev_av3, "%s", av); break; }
        }
    }
    if (pick) {
        const char *ls = jget(pick, "livestream"), *ch = jget(pick, "channel"), *u = jget(pick, "user");
        jcopy(ch, "slug", s->slug, sizeof s->slug);
        s->channel_id = (unsigned long)jnum(jget(ch, "id"));
        jcopy(u, "username", s->name, sizeof s->name);
        jcopy(u, "profile_picture_url", s->avatar, sizeof s->avatar);
        jcopy(ls, "title", s->title, sizeof s->title);
        jcopy(ls, "language", s->lang, sizeof s->lang);
        s->viewers = (int)jnum(jget(ls, "view_count"));
        s->mature = is_true(jget(ls, "is_mature"));
        if (s->channel_id) snprintf(s->thumb, sizeof s->thumb, "https://web.kick.com/api/v1/channels/%lu/thumbnail.jpeg?height=160", s->channel_id);
        s->live = 1;
        if (!s->name[0]) snprintf(s->name, sizeof s->name, "%s", s->slug);
    }
    sh_resp_free(&r);
    return pick != NULL;
}
static int ev_has(const klist_t *L, const char *slug) { for (int i = 0; i < L->n; i++) if (!strcmp(L->v[i].slug, slug)) return 1; return 0; }
/* "2026-12-18T18:00:00Z" -> segundos UTC (0 si no se entiende) */
static long long ev_epoch(const char *t) {
    int Y, M, D, h = 0, m = 0, sc = 0;
    if (!t || sscanf(t, "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &m, &sc) < 3) return 0;
    return sh_clock_epoch(Y, M, D, h, m, sc);
}
/* v1.6: un evento "especial" es el de la categoria Special Events o cualquier evento con fecha de fin y de duracion
 * limitada (hasta 45 dias: tour por Japon, torneos, maratones). Los servidores de roleplay (GTA RP...) no tienen
 * fin o duran meses: no son eventos especiales. */
#define EV_MAX_DAYS 45
#define EV_BIG_VIEWS 100000   /* espectadores del evento: por encima, se muestra aunque no sea del idioma elegido */
/* un evento del JSON de Kick -> kevent_t; 0 si no sirve (borrador, terminado, apuestas ocultas, sin datos) */
static int ev_parse(const char *e, kevent_t *ev) {
    char ph[8], cs[64], b[400];
    memset(ev, 0, sizeof *ev);
    if (!e || *e != '{' || is_true(jget(e, "is_draft"))) return 0;
    jcopy(e, "phase", ph, sizeof ph);
    if (!strcmp(ph, "live")) ev->phase = KEV_LIVE; else if (!strcmp(ph, "pre")) ev->phase = KEV_PRE; else return 0;
    const char *cat = jget(e, "category");
    jcopy(cat, "name", ev->cat, sizeof ev->cat); jcopy(cat, "slug", cs, sizeof cs);
    if (!k_show_mature && kick_is_gambling(ev->cat, cs)) return 0;
    ev->special = !strcmp(cs, "special-events");
    {   /* v1.6: evento de duracion limitada (con fin) tambien cuenta; uno que ya termino no se muestra */
        char st[24], en[24]; long long t0, t1;
        jcopy(e, "start_time", st, sizeof st); jcopy(e, "end_time", en, sizeof en);
        t0 = ev_epoch(st); t1 = ev_epoch(en);
        if (t1 && t0 && t1 - t0 <= (long long)EV_MAX_DAYS * 86400) ev->special = 1;
        if (t1 && sh_clock_synced() && sh_clock_now() > t1 + 600) return 0;   /* terminado (Kick tarda en pasarlo a "post") */
    }
    ev->nlive = (int)jnum(jget(e, "num_livestreams"));
    if (ev->phase == KEV_LIVE && ev->nlive <= 0) return 0;   /* "en vivo" sin ningun directo: nada para ver */
    jcopy(e, "id", ev->id, sizeof ev->id);
    jcopy(e, "title", ev->title, sizeof ev->title);
    const char *og = jget(e, "organiser");
    jcopy(jget(og, "channel"), "slug", ev->org, sizeof ev->org);
    ev->org_cid = (unsigned long)jnum(jpath(og, "channel.id"));
    jcopy(jget(og, "user"), "username", ev->org_name, sizeof ev->org_name);
    jcopy(jget(og, "user"), "profile_picture_url", b, 190); snprintf(ev->org_avatar, sizeof ev->org_avatar, "%s", b);
    if (!ev->id[0] || !ev->title[0] || !valid_slug(ev->org)) return 0;
    jcopy(e, "start_time", ev->start, sizeof ev->start);
    ev->views = (int)jnum(jget(e, "view_count"));
    const char *as = jget(e, "assets");
    /* v1.5: la tarjeta en vivo de kick.com/events usa el arte 16:9 (promo_banner); si no, el banner ancho o el fondo */
    { static const char *const k[] = { "promo_banner", "banner", "background" }; static const int wd[] = { 480, 640, 480 };
      for (int i = 0; i < 3 && !ev->banner[0]; i++) { b[0] = 0; jcopy(as, k[i], b, 200); ev_banner(b, wd[i], ev->banner, sizeof ev->banner); } }
    /* poster 3:4 para la tarjeta de proximo (si no, el mismo arte de arriba) */
    { b[0] = 0; jcopy(as, "promo_poster", b, 200); ev_banner(b, 240, ev->poster, sizeof ev->poster); }
    jcopy(e, "end_time", ev->end, sizeof ev->end);
    jcopy(e, "description", ev->desc, sizeof ev->desc);
    jcopy(e, "default_language", ev->lang, sizeof ev->lang);
    { char pc[12]; jcopy(jget(e, "palette"), "accent_promo_poster", pc, sizeof pc);
      if (pc[0] == '#' && strlen(pc) >= 7) ev->tint = (u32)strtoul(pc + 1, NULL, 16); }
#ifdef TEST_NO_EVENT_ART
    ev->banner[0] = 0; ev->poster[0] = 0;   /* SOLO prueba en Dolphin: evento sin imagen -> banner del canal */
#endif
    return 1;
}
/* evento sin imagen propia: el banner del canal (kick.com/api/v2/channels/<slug>, banner_image), como en la
 * pagina del canal; como mucho EV_CHAN_MAX pedidos por carga */
#define EV_CHAN_MAX 4
static int ev_chan_req = 0;
static void ev_channel_banner(const char *slug, char *out, int sz) {
    char url[160], e2[160]; sh_resp_t r;
    if (ev_chan_req >= EV_CHAN_MAX || !valid_slug(slug)) return;
    ev_chan_req++;
    snprintf(url, sizeof url, "https://kick.com/api/v2/channels/%s", slug);
    if (kget(url, &r, e2, sizeof e2)) {
        kstream_t *c = calloc(1, sizeof *c); char pu[16];
        if (c && kick_parse_channel(r.data, c, pu, sizeof pu) >= 0 && !strncmp(c->banner, "https://", 8)) snprintf(out, sz, "%s", c->banner);
        free(c);
    }
    sh_resp_free(&r);
}
kevx_t kw_evx[KEV_OUT];
static kevx_t evx_stage[KEV_OUT];   /* v1.6: se arma aca y se publica en kw_evx solo al terminar (la tira puede dibujarse mientras se refresca) */
/* agrega la tarjeta de un evento (un directo concreto); 1 si se agrego */
static int ev_card(klist_t *out, const kevent_t *ev) {
    kstream_t tmp; memset(&tmp, 0, sizeof tmp);
    if (out->n >= KEV_OUT) return 0;
    if (ev->phase == KEV_LIVE) {
        char e2[160];
        if (ev_main_stream(ev, &tmp, e2, sizeof e2) <= 0) return 0;
    } else {
        snprintf(tmp.slug, sizeof tmp.slug, "%s", ev->org);
        snprintf(tmp.name, sizeof tmp.name, "%s", ev->org_name[0] ? ev->org_name : ev->org);
        snprintf(tmp.avatar, sizeof tmp.avatar, "%s", ev->org_avatar);
        snprintf(tmp.title, sizeof tmp.title, "%s", ev->title);
        snprintf(tmp.start, sizeof tmp.start, "%s", ev->start);
        tmp.channel_id = ev->org_cid; tmp.live = 0;
    }
    if (ev_has(out, tmp.slug)) return 0;
    kstream_t *s = klist_add(out); if (!s) return 0;
    *s = tmp;
    snprintf(s->bio, sizeof s->bio, "%s", ev->title);
    snprintf(s->banner, sizeof s->banner, "%s", ev->banner);   /* imagen de la tarjeta: la del evento... */
    if (!s->banner[0]) ev_channel_banner(s->slug, s->banner, sizeof s->banner);   /* ...o el banner del canal */
    snprintf(s->cat, sizeof s->cat, "%s", ev->cat);
    s->verified = ev->featured;
    {   /* extras para el diseno de kick.com/events (paralelo a out) */
        int ix = out->n - 1; char d[200];
        if (ix >= 0 && ix < KEV_OUT) {
            kevx_t *x = &evx_stage[ix]; memset(x, 0, sizeof *x);
            snprintf(d, sizeof d, "%s", ev->desc);
            for (char *q = d; *q; q++) if ((unsigned char)*q < ' ') *q = ' ';
            snprintf(x->desc, sizeof x->desc, "%s", d);
            snprintf(x->poster, sizeof x->poster, "%s", ev->poster[0] ? ev->poster : s->banner);   /* sin poster: el arte del evento o el banner del canal */
            snprintf(x->end, sizeof x->end, "%s", ev->end);
            snprintf(x->lang, sizeof x->lang, "%s", ev->lang);
            x->tint = ev->tint; x->nch = ev->nlive;
            if (ev->phase == KEV_LIVE) { snprintf(x->av2, sizeof x->av2, "%s", ev_av2); snprintf(x->av3, sizeof x->av3, "%s", ev_av3); }
        }
    }
    kstream_style(s);
    return 1;
}
/* v1.6: sin eventos en vivo, o si Kick no responde, la tira muestra los directos destacados de la portada
 * (kick.com/stream/featured-livestreams): nunca queda una tira vieja ni vacia */
#define EV_FALLBACK_N 4
static int ev_fallback(klist_t *out, int maxn) {
    klist_t f = { NULL, 0, 0 }; char e2[160]; int i, n = 0;
    if (kw_featured(&f, e2, sizeof e2) <= 0) { klist_clear(&f); return 0; }
    for (i = 0; i < f.n && n < maxn && out->n < KEV_OUT; i++) {
        const kstream_t *src = &f.v[i]; kstream_t *s;
        if (!src->live || ev_has(out, src->slug)) continue;
        s = klist_add(out); if (!s) break;
        *s = *src; s->bio[0] = 0; s->banner[0] = 0;   /* titulo = el del directo; imagen = su miniatura */
        memset(&evx_stage[out->n - 1], 0, sizeof evx_stage[0]);   /* nch = 0: tarjeta de directo suelto */
        kstream_style(s);
        n++;
    }
    klist_clear(&f);
    return n;
}
static int ev_live_cards(const klist_t *L) { int i, n = 0; for (i = 0; i < L->n; i++) n += L->v[i].live; return n; }
static void ev_publish(const klist_t *out) { (void)out; if (ev_bg_th != LWP_THREAD_NULL && ev_bg_th == LWP_GetSelf()) return; memcpy(kw_evx, evx_stage, sizeof kw_evx); }
/* en segundo plano la publicacion (kw_evx) la hace el hilo principal al aplicar la lista nueva */
void kw_events_publish(void) { memcpy(kw_evx, evx_stage, sizeof kw_evx); }
int kw_events(klist_t *out, char *err, int esz) {
    sh_resp_t r; const char *arr, *e; int lml = 0, lmp = 0, i, nf = 0, tried = 0;
    char url[160];
    kevlist_t *cl = calloc(3, sizeof(kevlist_t));   /* candidatos (en vivo, proximos, destacado): ~18 KB, solo mientras carga */
    ev_chan_req = 0;
    memset(evx_stage, 0, sizeof evx_stage);
    if (!cl) { snprintf(err, esz, "%s", T("Sin memoria al cargar directos.")); return -1; }
    kevlist_t *cp = cl + 1, *cf = cl + 2;
#ifdef TEST_NO_EVENTS
    snprintf(err, esz, "prueba: sin eventos"); free(cl); return -1;   /* SOLO prueba en Dolphin del reemplazo por destacados */
#endif
    /* 1) el evento destacado de Kick (el banner especial de la portada; "data": null si no hay ninguno) */
#ifdef TEST_FEATURED_ID   /* SOLO prueba en Dolphin: un evento conocido hace de "destacado" (hoy Kick no tiene ninguno) */
    snprintf(url, sizeof url, "https://web.kick.com/api/v1/events/%s", TEST_FEATURED_ID);
#else
    if (k_lang == 1) snprintf(url, sizeof url, "https://web.kick.com/api/v1/events/featured");
    else snprintf(url, sizeof url, "https://web.kick.com/api/v1/events/featured?language=%s", k_langs[k_lang]);
#endif
#ifdef TEST_NO_SPECIALS
    memset(&r, 0, sizeof r); if (0) {
#else
    if (kget(url, &r, err, esz)) {
#endif
        const char *d = jpath(jws(r.data), "data"); d = d ? jws(d) : NULL;
        if (d && *d == '[') { for (e = jarr_first(d); e && cf->n < 3; e = jarr_next(e)) if (ev_parse(e, &cf->v[cf->n])) cf->v[cf->n++].featured = 1; }
        else if (d && *d == '{') { const char *x = jget(d, "event"); if (ev_parse(x && *jws(x) == '{' ? jws(x) : d, &cf->v[0])) { cf->v[0].featured = 1; cf->n = 1; } }
    }
    sh_resp_free(&r);
    /* 2) eventos especiales (categoria Special Events o de duracion limitada) en vivo y proximos */
    if (!kget("https://web.kick.com/api/v1/events/browse", &r, err, esz)) {
        sh_resp_free(&r);
        for (i = 0; i < cf->n; i++) nf += ev_card(out, &cf->v[i]);
        if (!ev_live_cards(out)) ev_fallback(out, EV_FALLBACK_N);
        free(cl); ev_publish(out); return out->n ? out->n : -1;
    }
    arr = jpath(jws(r.data), "data.events");
    if (!arr) { snprintf(err, esz, "%s", T("Respuesta inesperada (no es JSON).")); sh_resp_free(&r); free(cl); return -1; }
    for (e = jarr_first(arr); e; e = jarr_next(e)) {
        kevent_t ev;
        if (!ev_parse(e, &ev) || !ev.special) continue;   /* solo eventos especiales */
#ifdef TEST_NO_SPECIALS
        continue;   /* SOLO prueba en Dolphin: dia sin eventos especiales (la tira no debe aparecer) */
#endif
        int dup = 0; for (i = 0; i < cf->n; i++) if (!strcmp(cf->v[i].id, ev.id)) dup = 1;
        if (dup) continue;
        if (ev.phase == KEV_PRE && sh_clock_synced()) {   /* proximos: solo los de los proximos 30 dias */
            long long t0 = ev_epoch(ev.start);
            if (t0 && t0 - sh_clock_now() > 30LL * 86400) continue;
        }
        int m = ev_lang_ok(e) || (ev.phase == KEV_LIVE && ev.views >= EV_BIG_VIEWS);   /* v1.6: un evento enorme (tour por Japon...) va en cualquier idioma */
        if (ev.phase == KEV_LIVE) ev_insert(cl, &lml, &ev, m, ev_live_before);
        else ev_insert(cp, &lmp, &ev, m, ev_pre_before);
    }
    sh_resp_free(&r);
    /* con pocos del idioma elegido se completa con los de otros idiomas; con 3 o mas, solo los del idioma */
    if (lml >= 3) cl->n = lml;
    if (lmp >= 3) cp->n = lmp;
    /* una sola tira: destacado de Kick, despues eventos en vivo (un directo por evento) y despues proximos;
     * se dejan hasta 2 lugares para proximos si los hay */
    for (i = 0; i < cf->n; i++) nf += ev_card(out, &cf->v[i]);
    int reserve = cp->n < 2 ? cp->n : 2;
    for (i = 0; i < cl->n && tried < KEV_LIVE_TRY && out->n < KEV_OUT - reserve; i++, tried++) ev_card(out, &cl->v[i]);
    int nlive = ev_live_cards(out);
    if (!nlive) nlive = ev_fallback(out, EV_FALLBACK_N);   /* sin eventos en vivo: destacados de Kick */
    for (i = 0; i < cp->n && out->n < KEV_OUT; i++) ev_card(out, &cp->v[i]);
    dlog("eventos: destacado de Kick %d (tarjetas %d), en vivo %d (probados %d, tarjetas %d), proximos %d -> %d tarjetas", cf->n, nf, cl->n, tried, nlive, cp->n, out->n);
    free(cl);
    ev_publish(out);
    return out->n;
}
int kw_events_bg(klist_t *out, char *err, int esz, const volatile int *cancel) {
    int r;
    ev_bg_cancel = cancel; ev_bg_th = LWP_GetSelf();
    r = kw_events(out, err, esz);
    ev_bg_th = LWP_THREAD_NULL;
    return r;
}
int kw_featured(klist_t *out, char *err, int esz) {
    char url[160]; sh_resp_t r; const char *arr, *e; int n = 0;
    snprintf(url, sizeof url, "https://kick.com/stream/featured-livestreams/%s", k_lang == 1 ? "en" : k_langs[k_lang]);
    if (!kget(url, &r, err, esz)) { sh_resp_free(&r); return -1; }
    arr = jget(jws(r.data), "data");
    for (e = arr ? jarr_first(arr) : NULL; e; e = jarr_next(e)) {
        const char *ch = jget(e, "channel"), *u = ch ? jget(ch, "user") : NULL, *cats = jget(e, "categories"), *c0 = cats ? jarr_first(cats) : NULL;
        char cs[64] = "";
        if (!is_true(jget(e, "is_live"))) continue;
        kstream_t *s = klist_add(out);
        if (!s) break;
        jcopy(ch, "slug", s->slug, sizeof s->slug);
        if (!valid_slug(s->slug)) { out->n--; continue; }
        jcopy(u, "username", s->name, sizeof s->name);
        jcopy(e, "session_title", s->title, sizeof s->title);
        if (c0) { jcopy(c0, "name", s->cat, sizeof s->cat); jcopy(c0, "slug", cs, sizeof cs); s->catid = (unsigned long)jnum(jget(c0, "id")); }
        jcopy(e, "start_time", s->start, sizeof s->start);
        small_thumb(jget(e, "thumbnail"), s->thumb, sizeof s->thumb);
        jcopy(u, "profile_pic", s->avatar, sizeof s->avatar);
        s->channel_id = (unsigned long)jnum(jget(e, "channel_id"));
        s->viewers = (int)jnum(jget(e, "viewer_count"));
        s->mature = is_true(jget(e, "is_mature"));
        s->gambling = kick_is_gambling(s->cat, cs);
        s->live = 1;
        if (!s->name[0]) snprintf(s->name, sizeof s->name, "%s", s->slug);
        kstream_style(s);
        n++;
    }
    sh_resp_free(&r);
    return n;
}
