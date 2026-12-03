/*
 * KickWii - cliente NO OFICIAL (fan-made) de kick.com para la Wii (Homebrew Channel).
 * Interfaz al estilo kick.com: barra superior con buscador, barra lateral de canales
 * recomendados, grilla de tarjetas en vivo (miniatura, EN VIVO, espectadores, avatar,
 * titulo, categoria), pagina de canal y reproductor a pantalla completa.
 * Datos: servidor companion en la LAN (miniaturas, proxy/transcodificacion) o directo
 * a kick.com. Datos publicos con login opcional y chat OAuth. No afiliado a Kick
 * ni a Nintendo.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include <fat.h>
#include <curl/curl.h>
#include "tv.h"
#include "guard.h"
#include "dlog.h"
#include "mem2.h"
#include "social.h"
static int chat_write_pressed,watch_social_pressed;
#include "catalog.h"

/* ---------------------------------------------------------------- layout (640/854x480) */
#define TOP_H    48
#define SB_W     150
#define MX       (SB_W + 12)
#define MW       (SCR_W - MX - 10)
#define HDR_Y    (TOP_H + 8)
#define CHIP_Y   (TOP_H + 36)
#define GRID_Y   (TOP_H + 66)
#define GRID_H   (SCR_H - GRID_Y)
#define CW       ((MW-(COLS-1)*CGAP_X)/COLS)
#define TH       (CW*9/16)
#define CH       (TH + 56)
#define CGAP_X   20
#define CGAP_Y   14
#define COLS     (gfx_widescreen()?3:2)

enum { SCR_HOME = 0, SCR_SEARCH, SCR_CHAN, SCR_WATCH, SCR_BROWSE, SCR_CLIPS, SCR_VODS };
static int screen = SCR_HOME, prev_screen = SCR_HOME;
static int fat_ok = 0, quit = 0;

static klist_t live;                 /* feed en vivo */
static char live_after[160] = "";
static int live_more = 0, live_loaded = 0;
static char live_err[220] = "";
static int *flt = NULL, nflt = 0, nhidden = 0;
static char cats[8][48],catsart[8][768]; static int ncats = 0, cat_sel = 0;
static int bsel=0,b_act=0,rec_pick=-1,watch_details=1;
static u64 layout_grace = 0;
static int watch_chat_started = 0;
static int browse_ids[KC_CAP],browse_n,browse_top,browse_gen=-1,browse_mature=-1;
static unsigned long browse_group;
static char browse_query[64];
static kc_category active_category;
#define BCOLS (gfx_widescreen()?6:4)
#define BCW ((MW-(BCOLS-1)*12)/BCOLS)
#define BCH (BCW+46)
static void browse_sync(void) {
    kc_status st;kc_status_get(&st);
    if(browse_gen==st.gen && browse_mature==k_show_mature)return;
    /* Turning +18 off can remove the selected parent group entirely. Never
       leave a hidden Gambling filter behind a misleading "All groups" label. */
    if(browse_mature!=k_show_mature && !k_show_mature && browse_group) {
        kc_group groups[24];int ng=kc_groups(groups,24,k_show_mature),found=0;
        for(int i=0;i<ng;i++)if(groups[i].id==browse_group)found=1;
        if(!found)browse_group=0;
    }
    int old=(bsel>=0&&bsel<browse_n)?browse_ids[bsel]:-1;
    browse_n=kc_view(browse_ids,KC_CAP,k_show_mature,browse_group,browse_query);
    bsel=0;for(int i=0;i<browse_n;i++)if(browse_ids[i]==old){bsel=i;break;}
    browse_gen=st.gen;browse_mature=k_show_mature;
}
static void browse_visible(void) {
    if(bsel<0)bsel=0;
    if(bsel>=browse_n)bsel=browse_n?browse_n-1:0;
    int row=bsel/BCOLS;if(row<browse_top)browse_top=row;if(row>=browse_top+2)browse_top=row-1;
    int max=(browse_n+BCOLS-1)/BCOLS-2;if(max<0)max=0;
    if(browse_top>max)browse_top=max;
    if(browse_top<0)browse_top=0;
}
static void browse_move(u32 d) {
    if(d&WPAD_BUTTON_LEFT)bsel=bsel>0?bsel-1:0;
    if(d&WPAD_BUTTON_RIGHT)bsel=bsel+1<browse_n?bsel+1:bsel;
    if(d&WPAD_BUTTON_UP)bsel=bsel>=BCOLS?bsel-BCOLS:bsel;
    if(d&WPAD_BUTTON_DOWN)bsel=bsel+BCOLS<browse_n?bsel+BCOLS:(browse_n?browse_n-1:0);
    if(d&(WPAD_BUTTON_LEFT|WPAD_BUTTON_RIGHT|WPAD_BUTTON_UP|WPAD_BUTTON_DOWN)) {
        if(in_ptr.virt)in_ptr.valid=0;
        browse_visible();
    }
}
/* scroll de la grilla de categorias con el puntero (como la grilla de inicio).
   Mueve la ventana visible una fila y arrastra la seleccion para que browse_visible()
   no la devuelva a la fila anterior. */
static u64 browse_edge_t = 0;
static void browse_scroll(int dr) {
    int max=(browse_n+BCOLS-1)/BCOLS-2;if(max<0)max=0;
    int top=browse_top+dr;if(top>max)top=max;if(top<0)top=0;
    if(top==browse_top)return;
    browse_top=top;
    int row=bsel/BCOLS,col=bsel%BCOLS;
    if(row<top)row=top;
    if(row>top+1)row=top+1;
    bsel=row*BCOLS+col;
    if(bsel>=browse_n)bsel=browse_n?browse_n-1:0;
}
static void browse_edge_scroll(void) {
    if(!in_ptr.valid||browse_n<=BCOLS*2)return;
    int dr=0;
    if(ui_hover(MX,SCR_H-36,MW,36))dr=1;              /* borde de abajo (pie de la grilla) */
    else if(ui_hover(MX,118,MW,20))dr=-1;              /* borde de arriba (entre el estado y la grilla) */
    if(!dr){browse_edge_t=0;return;}
    u64 now=gettime();
    if(browse_edge_t&&ticks_to_millisecs(now-browse_edge_t)<300)return;
    browse_edge_t=now;browse_scroll(dr);
}
static void browse_enter(void) {
    if(!kc_start())ui_toast(T("No se pudo cargar el catálogo de Kick."));
    browse_sync();browse_visible();screen=SCR_BROWSE;
}
static int sel = 0;                  /* indice en flt (o "mostrar mas" = nflt) */
static int scroll = 0, scroll_t = 0;

static klist_t results;              /* busqueda */
static char search_q[48] = "";
static int rsel = 0, rscroll = 0;
static char search_err[220] = "";

static kstream_t chan;               /* canal abierto */
static char chan_err[220] = "";
static int chan_focus = 0;           /* 0 ver, 1 modo, 2 volver */

static kstream_t pinfo;              /* canal que se esta viendo */
static int playing = 0;
static u64 osd_t = 0;
static const tv_pic_t *curpic = NULL;
static long k_time_off = 0;          /* reloj UTC del servidor - reloj de la Wii */
static FILE *atlog = NULL;

static u64 t_start = 0;
static int at_block = 0;             /* prueba automatica: no avanzar el guion durante un pedido */
#define LOG(...) do { if (atlog) { fprintf(atlog, "[%6.1fs] ", t_start ? ticks_to_millisecs(gettime() - t_start) / 1000.0 : 0.0); fprintf(atlog, __VA_ARGS__); fputc('\n', atlog); fflush(atlog); } } while (0)
#define BUSY(x) do { at_block = 1; x; at_block = 0; in_flush(); } while (0)

/* ---------------------------------------------------------------- utilidades */
static void fmt_count(int n, char *o, int sz) {
    if (n >= 1000000) snprintf(o, sz, "%d,%d M", n / 1000000, (n / 100000) % 10);
    else if (n >= 10000) snprintf(o, sz, T("%d mil"), n / 1000);
    else if (n >= 1000) snprintf(o, sz, T("%d,%d mil"), n / 1000, (n / 100) % 10);
    else snprintf(o, sz, "%d", n);
}

static long days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}
/* "hace 2 h 15 min" a partir de start (UTC, "2026-11-04T20:22:43Z" o "2026-11-04 17:06:58") */
static void fmt_since(const char *start, char *o, int sz) {
    int Y, M, D, h, m, s;
    o[0] = 0;
    if (!k_server_ok || !start[0] || sscanf(start, "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &m, &s) != 6) return;
    long t0 = days_from_civil(Y, M, D) * 86400L + h * 3600 + m * 60 + s;
    long now = (long)sh_clock_now() + k_time_off;
    long mins = (now - t0) / 60;
    if (mins < 0 || mins > 60 * 72) return;
    if (mins < 60) {
        if (mins < 1) mins = 1;
        if (mins == 1) snprintf(o, sz, T("hace 1 minuto"));
        else snprintf(o, sz, T("hace %ld min"), mins);
    } else snprintf(o, sz, T("hace %ld h %ld min"), mins / 60, mins % 60);
}

static int hidden_by_filter(const kstream_t *s) { return !k_show_mature && (s->mature || s->gambling); }

static void rebuild_filter(void) {
    int i, j;
    int *replacement = malloc(sizeof(int) * (live.n + 1));
    int *previous = flt; flt = replacement; free(previous);
    nflt = 0; nhidden = 0;
    if (!flt || (live.n && !live.v)) {
        ncats = cat_sel = sel = 0;
        ui_toast(T("Sin memoria para filtrar la lista. Reintentá actualizar."));
        return;
    }
    /* categorias (en orden de aparicion = por espectadores) */
    ncats = 0;
    for (i = 0; i < live.n && ncats < 8; i++) {
        if (hidden_by_filter(&live.v[i]) || !live.v[i].cat[0]) continue;
        for (j = 0; j < ncats; j++) if (!strcmp(cats[j], live.v[i].cat)) break;
        if (j == ncats) {snprintf(cats[ncats],sizeof(cats[0]),"%s",live.v[i].cat);snprintf(catsart[ncats],sizeof(catsart[0]),"%s",live.v[i].catart);ncats++;}
    }
    if (cat_sel < 0 || cat_sel > ncats) cat_sel = 0;
    for (i = 0; i < live.n; i++) {
        if (hidden_by_filter(&live.v[i])) { nhidden++; continue; }
        if (cat_sel && strcmp(live.v[i].cat, cats[cat_sel - 1])) continue;
        flt[nflt++] = i;
    }
    if (sel < 0) sel = 0;
    if (sel > nflt) sel = nflt;
}

/* Language table is static; keep all three entry points in sync. */
static void next_language(void) {
    if (k_lang < 0 || k_lang >= k_nlangs) k_lang = 0;
    k_lang = (k_lang + 1) % k_nlangs;
    sel = scroll = scroll_t = rsel = rscroll = 0;
    cfg_save();
}
static const kstream_t *filtered_stream(int i) {
    if (!flt || !live.v || i < 0 || i >= nflt || flt[i] < 0 || flt[i] >= live.n) return NULL;
    return &live.v[flt[i]];
}

/* ---------------------------------------------------------------- red (a pedido) */
static void load_live(int reset) {
    ui_backdrop_suspend(1);
    char err[220] = "";
    int more = 0;
    sui_busy("KickWii", reset ? T("Cargando canales en vivo...") : T("Cargando m\xc3\xa1s canales..."));
    if (reset) {
        thumbs_flush();
        /* busy_draw()/curl progress can re-enter draw_home(): never leave stale
           filter indices pointing into a cleared or partially rebuilt list. */
        free(flt); flt = NULL; nflt = nhidden = ncats = 0;
        live_more = 0; cat_sel = sel = 0; scroll = scroll_t = 0;
        klist_clear(&live); live_after[0] = 0;
    }
    int r;
    BUSY(r = active_category.id ? kw_category_live(active_category.id,live_after,sizeof(live_after),&live,&more,err,sizeof(err)) : kw_live(live_after, sizeof(live_after), &live, &more, err, sizeof(err)));
    if(active_category.id)for(int ci=0;ci<live.n;ci++){
        snprintf(live.v[ci].catart,sizeof(live.v[ci].catart),"%s",active_category.art);
        live.v[ci].gambling=active_category.gambling;
        if(active_category.mature)live.v[ci].mature=1;
    }
    live_loaded = 1;
    live_more = r > 0 && more;
    snprintf(live_err, sizeof(live_err), "%s", r < 0 ? err : "");
    if (r < 0) ui_toast(err);
    LOG("live: r=%d n=%d more=%d mock=%d err=%s", r, live.n, live_more, k_last_mock, err);
    rebuild_filter();
    sui_busy_end();
    ui_backdrop_suspend(0);
}

static void check_server(void) {
    char err[200] = "";
    if (!k_server[0]) { k_server_ok = 0; return; }
    sui_busy("KickWii", T("Conectando con el servidor companion..."));
    int ok; BUSY(ok = kw_health(err, sizeof(err)));
    sui_busy_end();
    if (ok) {
        sh_resp_t r; char url[200];
        snprintf(url, sizeof(url), "%s/wii/health", k_server);
        if (sh_request("GET", url, NULL, NULL, NULL, &r) == 0 && r.data) {
            const char *v = jget(jws(r.data), "time");
            if (v) k_time_off = (long)jnum(v) - (long)sh_clock_now();
        }
        sh_resp_free(&r);
    } else ui_toast(err);
    LOG("health: ok=%d err=%s", ok, err);
}

static kvodlist_t vods;
static int watching_clip = 0;
static int vod_sel = 0, vods_loaded = 0, watching_vod = 0, vod_act = 0, vod_arg = 0, vod_row_pg = 0;
static char vods_for[48] = "", vods_err[220] = "";
static kvod_t cur_vod;
static void open_channel(const kstream_t *from, const char *slug) {
    char err[220] = "";
    if (from) chan = *from; else { memset(&chan, 0, sizeof(chan)); snprintf(chan.slug, sizeof(chan.slug), "%s", slug); }
    sui_busy("KickWii", T("Abriendo canal..."));
    int r; BUSY(r = kw_channel(slug, &chan, err, sizeof(err)));
    sui_busy_end();
    snprintf(chan_err, sizeof(chan_err), "%s", r < 0 ? err : "");
    if (r < 0 && !from) { ui_toast(err); return; }
    LOG("channel %s: r=%d live=%d viewers=%d cat=%s err=%s", slug, r, chan.live, chan.viewers, chan.cat, err);
    vods_loaded = 0; vod_sel = 0; vod_row_pg = 0; vods_err[0] = 0;
    if (r >= 0 || chan.slug[0]) {
        char e2[220] = "";
        sui_busy("KickWii", T("Cargando VODs..."));
        int vr; BUSY(vr = kw_vods(chan.slug, &vods, e2, sizeof(e2)));
        sui_busy_end();
        snprintf(vods_err, sizeof(vods_err), "%s", vr < 0 ? e2 : "");
        if (vr >= 0 && !vods.n && vods.hidden) snprintf(vods_err, sizeof(vods_err), T("Oculto por el filtro: %s. Se cambia en Ajustes."), T("contenido +18"));
        snprintf(vods_for, sizeof(vods_for), "%s", chan.slug);
        vods_loaded = 1;
        LOG("vods %s: r=%d n=%d hidden=%d err=%s", chan.slug, vr, vods.n, vods.hidden, e2);
    }
    chan_focus = chan.live ? 0 : (vods.n ? 6 : 2);
    prev_screen = screen == SCR_CHAN ? prev_screen : screen;
    screen = SCR_CHAN;
}

static const kstream_t *recommendation(const char *slug,int nth) {
    int i;for(i=0;i<live.n;i++)if(!hidden_by_filter(&live.v[i])&&strcmp(live.v[i].slug,slug)) {
        if(!nth--)return &live.v[i];
    }
    return NULL;
}
static void warm_watch_images(void) {
    const char *paths[8];int n=0,i,ready;
    paths[n++]=chan.avatar;paths[n++]=chan.thumb;paths[n++]=chan.banner;paths[n++]=chan.catart;
    for(i=0;i<4;i++){const kstream_t *r=recommendation(chan.slug,i);if(r)paths[n++]=r->thumb;}
    ui_set_backdrop(NULL);sui_busy("KickWii",T("Preparando imagenes del directo..."));
    thumbs_pause(0);at_block=1;u64 start=gettime();
    do {thumbs_frame();ready=0;for(i=0;i<n;i++)if(!paths[i][0]||thumb_get(paths[i]))ready++;
        ui_busy_tick();if(ready==n)break;usleep(50000);
    }while(ticks_to_millisecs(gettime()-start)<8000);
    LOG("image prefetch: %d/%d ready",ready,n);at_block=0;sui_busy_end();thumbs_pause(1);
}
static void start_watch(void) {
    kc_pause(1);
    warm_watch_images();
    watch_details=k_chat_on;
    static char url[4096];
    char refresh[300], err[220] = "";
    int max_h = 360;
    if (!kw_play_url(&chan, url, sizeof(url), refresh, sizeof(refresh), &max_h, err, sizeof(err))) { thumbs_pause(0); ui_toast(err); LOG("play: %s", err); return; }
    pinfo = chan;
    tp_set_limits(max_h, refresh);
    intro_music_stop();
    tp_play(url, VM_AUTO);
    if(auth_due())auth_ensure();
    watch_chat_started = watch_details;
    if (watch_chat_started) chat_start(&pinfo);
    watching_clip = 0; watching_vod = 0;
    playing = 1;
    screen = SCR_WATCH;
    osd_t = gettime();
    LOG("play: channel=%s direct=%d",pinfo.slug,!k_server[0]);
    dlog("ver canal %s (%s)", pinfo.slug, k_server[0] ? "servidor LAN" : "directo");
}

static void stop_watch(void) { chat_stop();tp_stop(); playing = 0; thumbs_pause(0); kc_pause(0); }

/* ---------------------------------------------------------------- clips del canal (v1.2, solo lectura) */
static kcliplist_t clips;
static int clip_period = 2, clip_sel = 0, clips_loaded = 0, cl_act = 0, cl_arg = 0;
static int watching_media(void) { return watching_clip || watching_vod; }
static int poll_sel = 0;
static char clips_for[48] = "", clips_err[220] = "";
static kclip_t cur_clip;
static const char *clip_period_name(int p) {
    return p == 0 ? T("24 horas") : p == 1 ? T("7 d\xc3\xad" "as") : p == 2 ? T("30 d\xc3\xad" "as") : T("Todo el tiempo");
}
static int clip_cols(void) { return gfx_widescreen() ? 4 : 3; }
static int clip_per_page(void) { return clip_cols() * 2; }
static void fmt_dur(int s, char *o, int sz) {
    if (s >= 3600) snprintf(o, sz, "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else snprintf(o, sz, "%d:%02d", s / 60, s % 60);
}
static void fmt_ago(const char *start, char *o, int sz) {
    int Y, M, D, h, m, sec;
    o[0] = 0;
    if (!start[0] || sscanf(start, "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return;
    long t0 = days_from_civil(Y, M, D) * 86400L + h * 3600 + m * 60 + sec;
    long t = (long)sh_clock_now() + k_time_off - t0;
    if (t < 0 || sh_clock_now() < 1700000000L) return;   /* reloj de la Wii sin fecha real */
    if (t < 3600) {
        long n = t / 60; if (n < 1) n = 1;
        if (n == 1) snprintf(o, sz, T("hace 1 minuto"));
        else snprintf(o, sz, T("hace %ld min"), n);
    } else if (t < 86400) {
        long n = t / 3600;
        if (n == 1) snprintf(o, sz, T("hace 1 hora"));
        else snprintf(o, sz, T("hace %ld h"), n);
    } else if (t < 86400L * 30) {
        long n = t / 86400;
        if (n == 1) snprintf(o, sz, T("hace 1 d\xc3\xad" "a"));
        else snprintf(o, sz, T("hace %ld d\xc3\xad" "as"), n);
    } else {
        long n = t / (86400L * 30); if (n < 1) n = 1;
        if (n == 1) snprintf(o, sz, T("hace 1 mes"));
        else snprintf(o, sz, T("hace %ld meses"), n);
    }
}
static void load_clips(int force) {
    char err[220] = "";
    int r;
    if (!force && clips_loaded && !strcmp(clips_for, chan.slug)) { screen = SCR_CLIPS; return; }
    kcliplist_clear(&clips);
    sui_busy("KickWii", T("Cargando clips..."));
    BUSY(r = kw_clips(chan.slug, clip_period, &clips, err, sizeof(err)));
    sui_busy_end();
    snprintf(clips_err, sizeof(clips_err), "%s", r < 0 ? err : "");
    if (r >= 0 && !clips.n && clips.hidden) snprintf(clips_err, sizeof(clips_err), T("Oculto por el filtro: %s. Se cambia en Ajustes."), T("contenido +18"));
    snprintf(clips_for, sizeof(clips_for), "%s", chan.slug);
    clips_loaded = 1; clip_sel = 0;
    LOG("clips %s period=%d: r=%d n=%d hidden=%d err=%s", chan.slug, clip_period, r, clips.n, clips.hidden, err);
    screen = SCR_CLIPS;
}
/* pagina siguiente de la API (cursor) cuando se llega al final de lo cargado */
static void more_clips(void) {
    char err[220] = ""; int r;
    if (!clips.more) return;
    sui_busy("KickWii", T("Cargando clips..."));
    BUSY(r = kw_clips(chan.slug, clip_period, &clips, err, sizeof(err)));
    sui_busy_end();
    if (r < 0) ui_toast(err);
    LOG("clips more: r=%d n=%d", r, clips.n);
}
static void start_clip(int i) {
    char err[220] = ""; char *pl = NULL;
    if (i < 0 || i >= clips.n) return;
    const kclip_t *c = &clips.v[i];
    if (!c->playable) { ui_toast(T("Clip solo 1080p (sin VOD): no se puede reproducir.")); return; }
    intro_music_stop();
    kc_pause(1);
    sui_busy("KickWii", T("Abriendo clip..."));
    int ok; BUSY(ok = kw_clip_playlist(chan.slug, c, &pl, err, sizeof(err)));
    sui_busy_end();
    if (!ok) { kc_pause(0); ui_toast(err); LOG("clip rejected: %s", err); return; }
    cur_clip = *c;
    pinfo = chan;
    snprintf(pinfo.title, sizeof(pinfo.title), "%s", c->title);
    snprintf(pinfo.thumb, sizeof(pinfo.thumb), "%s", c->thumb);
    pinfo.viewers = c->views;
    chat_stop();
    thumbs_pause(1);
    tp_play_clip(pl, c->duration);
    free(pl);
    watching_clip = 1; watch_details = 0; watch_chat_started = 0;
    playing = 1;
    screen = SCR_WATCH;
    osd_t = gettime();
    LOG("play clip %s (%d s)", c->id, c->duration);
}

static void fmt_date(const char *start, char *o, int sz) {
    int Y, M, D, h, m, sec;
    o[0] = 0;
    if (!start || !start[0] || sscanf(start, "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &m, &sec) < 3)
        return;
    snprintf(o, sz, "%02d/%02d/%04d", D, M, Y);
}

static void show_vods(void) {
    if (!vods_loaded || strcmp(vods_for, chan.slug)) {
        char e2[220] = "";
        sui_busy("KickWii", T("Cargando VODs..."));
        int vr; BUSY(vr = kw_vods(chan.slug, &vods, e2, sizeof(e2)));
        sui_busy_end();
        snprintf(vods_err, sizeof(vods_err), "%s", vr < 0 ? e2 : "");
        if (vr >= 0 && !vods.n && vods.hidden) snprintf(vods_err, sizeof(vods_err), T("Oculto por el filtro: %s. Se cambia en Ajustes."), T("contenido +18"));
        snprintf(vods_for, sizeof(vods_for), "%s", chan.slug);
        vods_loaded = 1; vod_sel = 0;
    }
    screen = SCR_VODS;
}

static void start_vod(int i) {
    char err[220] = ""; char *url = NULL;
    if (i < 0 || i >= vods.n) return;
    const kvod_t *v = &vods.v[i];
    if (!v->playable) { ui_toast(T("Este VOD no se puede reproducir.")); return; }
    intro_music_stop();
    kc_pause(1);
    sui_busy("KickWii", T("Abriendo VOD..."));
    int ok; BUSY(ok = kw_vod_variant(v, &url, err, sizeof(err)));
    sui_busy_end();
    if (!ok) { kc_pause(0); ui_toast(err[0] ? err : T("Este VOD no se puede reproducir.")); LOG("vod rejected: %s", err); return; }
    cur_vod = *v;
    pinfo = chan;
    snprintf(pinfo.title, sizeof(pinfo.title), "%s", v->title);
    snprintf(pinfo.thumb, sizeof(pinfo.thumb), "%s", v->thumb);
    pinfo.viewers = v->views;
    chat_stop();
    thumbs_pause(1);
    if (playing) tp_stop();
    tp_play_vod(url, v->duration);
    free(url);
    watching_vod = 1; watching_clip = 0; watch_details = 0; watch_chat_started = 0;
    playing = 1;
    screen = SCR_WATCH;
    osd_t = gettime();
    LOG("play vod %s (%d s)", v->id, v->duration);
}

static void do_search(void) {
    char q[48];
    snprintf(q, sizeof(q), "%s", search_q);
    if (!sui_text_input(T("Buscar en Kick"), T("Escrib\xc3\xad el nombre de un canal o su slug (kick.com/slug). +: buscar"), q, sizeof(q) - 1)) return;
    char *p = q; while (*p == ' ') p++;
    int n = strlen(p); while (n && p[n - 1] == ' ') p[--n] = 0;
    if (!*p) return;
    snprintf(search_q, sizeof(search_q), "%s", p);
    klist_clear(&results); rsel = 0; rscroll = 0;
    char err[220] = "";
    sui_busy(T("Buscar"), T("Buscando canales..."));
    int r; BUSY(r = kw_search(search_q, &results, err, sizeof(err)));
    sui_busy_end();
    snprintf(search_err, sizeof(search_err), "%s", r < 0 ? err : "");
    LOG("search '%s': r=%d err=%s", search_q, r, err);
    screen = SCR_SEARCH;
}

/* ---------------------------------------------------------------- dibujo: piezas */
static void text_bold(const Font *f, int x, int y, const char *s, u32 c) { gfx_text(f, x, y, s, c); gfx_text(f, x + 1, y, s, c); }

static void live_pill(int x, int y) {
    int w = gfx_text_w(&font_small, T("EN VIVO")) + 12;
    gfx_rrect(x, y, w, 17, 4, C_ACCENT, 255);
    text_bold(&font_small, x + 6, y + 1, T("EN VIVO"), C_DARK);
}

static void viewers_pill(int x, int y, int n, const char *suffix) {
    char v[24], t[48];
    fmt_count(n, v, sizeof(v));
    snprintf(t, sizeof(t), "%s%s", v, suffix);
    int w = gfx_text_w(&font_small, t) + 12;
    gfx_rrect(x, y, w, 17, 4, 0x000000, 190);
    gfx_text(&font_small, x + 6, y + 1, t, C_TEXT);
}

static int chip(int x, int y, const char *t, int on, int maxw) {
    int w = gfx_text_w(&font_small, t) + 16;
    if (maxw && w > maxw) w = maxw;
    int hov = ui_hover(x, y, w, 20);
    gfx_rrect(x, y, w, 20, 10, on ? C_ACCENT : (hov ? 0x30343A : C_PANEL2), 255);
    gfx_text_fit(&font_small, x + 8, y + 2, t, on ? C_DARK : (hov ? C_TEXT : C_DIM), w - 14);
    return w;
}

static void placeholder(const kstream_t *s, int x, int y, int w, int h, const Font *f) {
    gfx_vgrad(x, y, w, h, s->color, gfx_mix(s->color, C_BG, 200));
    gfx_text_c(f, x + w / 2, y + h / 2 - f->line_h / 2 - 4, s->shortn, 0xFFFFFF);
    if (h > 60) {
        char t[80]; snprintf(t, sizeof(t), "kick.com/%s", s->slug);
        gfx_text_c(&font_small, x + w / 2, y + h / 2 + f->line_h / 2, t, gfx_mix(0xFFFFFF, s->color, 90));
    }
}

static void avatar(const kstream_t *s, const char *path, int x, int y, int d, int ring) {
    const kimg_t *im = thumb_get(path);
    if (ring) gfx_circle(x + d / 2, y + d / 2, d / 2 + 3, C_ACCENT, 255);
    if (im) gfx_blit_scaled_round(im->px, im->w, im->h, x, y, d, d, d/2);
    else {
        gfx_circle(x + d / 2, y + d / 2, d / 2, s->color, 255);
        const Font *f = d >= 56 ? &font_title : (d >= 36 ? &font_bold : &font_small);
        gfx_text_c(f, x + d / 2, y + (d - f->line_h) / 2, s->shortn, 0xFFFFFF);
    }
}

static void wordmark(int x, int y) {
    text_bold(&font_title, x, y, "KICK", C_ACCENT);
    int w = gfx_text_w(&font_title, "KICK") + 2;
    text_bold(&font_small, x + w + 2, y + 9, "wii", C_TEXT);
}

/* ---------------------------------------------------------------- barra superior + lateral */
enum { TB_NONE = 0, TB_HOME, TB_SEARCH, TB_SETTINGS, TB_BROWSE, TB_ACCOUNT };
static int topbar(void) {
    int act = TB_NONE;
    gfx_rect(0, 0, SCR_W, TOP_H, C_BG2);
    gfx_rect(0, TOP_H - 1, SCR_W, 1, 0x000000);
    wordmark(14, 10);
    if (ui_click(10, 4, 110, 40)) act = TB_HOME;
    /* Cat. button and account chip grow with the translated label; the search box takes what is left. */
    int catw = gfx_text_w(&font_bold, T("Cat.")) + 16; if (catw < 44) catw = 44;
    const char *alab = auth_ready() ? auth_login() : (auth_has_session() ? (auth_login()[0] ? auth_login() : T("Cuenta")) : T("Entrar"));
    int acw = gfx_text_w(&font_small, alab) + 40; if (acw < 84) acw = 84; if (acw > 124) acw = 124;
    int acx = SCR_W - 168 - acw;
    if(ui_button(110,10,catw,28,T("Cat."),0,BS_NORMAL,screen==SCR_BROWSE))act=TB_BROWSE;
    /* buscador */
    int sx = 110 + catw + 6, sw = acx - 8 - sx, sy = 10, sh = 28;
    int hov = ui_hover(sx, sy, sw, sh);
    gfx_rrect(sx, sy, sw, sh, 8, C_PANEL, 255);
    gfx_rframe(sx, sy, sw, sh, 8, 1, hov ? C_ACCENT : C_LINE, 255);
    gfx_text_fit(&font_small, sx + 12, sy + 6, search_q[0] ? search_q : T("Buscar canal o slug..."), search_q[0] ? C_TEXT : C_FAINT, sw - 60);
    gfx_rrect(sx + sw - 36, sy, 36, sh, 8, C_PANEL2, 255);
    gfx_icon(IC_SEARCH, sx + sw - 18, sy + sh / 2, 14, C_TEXT);
    if (ui_click(sx, sy, sw, sh)) act = TB_SEARCH;
    /* estado del servidor */
    u32 dc = !k_server[0] ? C_WARN : (k_server_ok ? (k_last_mock ? C_WARN : C_ACCENT) : C_LIVE);
    const char *dl = !k_server[0] ? T("Directo") : (k_server_ok ? (k_last_mock ? T("DEMO") : T("LAN")) : T("Sin servidor"));
    gfx_circle(SCR_W-164, 24, 5, dc, 255);
    gfx_text(&font_small, SCR_W-154, 16, dl, C_DIM);
    /* chip de cuenta: avatar + nombre (o "Entrar") */
    {
        int cx = acx, cw = acw, hovc = ui_hover(cx, 8, cw, 32);
        gfx_rrect(cx, 8, cw, 32, 16, hovc ? C_PANEL2 : C_PANEL, 255);
        gfx_rframe(cx, 8, cw, 32, 16, 1, auth_ready() ? C_ACCENT : C_LINE, 255);
        const kimg_t *ai = auth_ready() && auth_avatar()[0] ? thumb_get(auth_avatar()) : NULL;
        if (ai) gfx_blit_scaled_round(ai->px, ai->w, ai->h, cx + 4, 12, 24, 24, 12);
        else { gfx_circle(cx + 16, 24, 12, auth_ready() ? C_ACCENT : C_PANEL2, 255); gfx_icon(IC_USER, cx + 16, 24, 14, auth_ready() ? C_DARK : C_DIM); }
        gfx_text_fit(&font_small, cx + 32, 16, alab, auth_ready() ? C_TEXT : C_DIM, cw - 38);
        if (ui_click(cx, 8, cw, 32)) act = TB_ACCOUNT;
    }
    if (ui_button(SCR_W-72, 10, 62, 28, NULL, IC_MENU, BS_NORMAL, 0)) act = TB_SETTINGS;
    gfx_text(&font_small, 0, 0, "", 0);
    return act;
}

static const char *sb_pick = NULL;
static void sidebar(void) {
    int i, y = TOP_H + 8, shown = 0;
    gfx_rect(0, TOP_H, SB_W, SCR_H - TOP_H, C_BG2);
    gfx_rect(SB_W - 1, TOP_H, 1, SCR_H - TOP_H, 0x000000);
    text_bold(&font_small, 10, y, T("RECOMENDADOS"), C_FAINT);
    y += 22;
    for (i = 0; i < live.n && shown < 12 && y + 30 < SCR_H - 22; i++) {
        const kstream_t *s = &live.v[i];
        if (hidden_by_filter(s)) continue;
        int hov = ui_hover(4, y, SB_W - 8, 30);
        if (hov) gfx_rrect(4, y, SB_W - 8, 30, 6, C_PANEL2, 255);
        avatar(s, s->avatar, 10, y + 3, 24, 0);
        char v[24]; fmt_count(s->viewers, v, sizeof(v));
        int vw = gfx_text_w(&font_small, v);
        gfx_text_fit(&font_small, 40, y + 1, s->name, C_TEXT, SB_W - 52 - vw - 10);
        gfx_text_fit(&font_small, 40, y + 14, s->cat, C_FAINT, SB_W - 50);
        gfx_circle(SB_W - 14 - vw, y + 9, 3, C_LIVE, 255);
        gfx_text(&font_small, SB_W - 8 - vw, y + 1, v, C_DIM);
        if (ui_click(4, y, SB_W - 8, 30)) sb_pick = s->slug;
        y += 31; shown++;
    }
    if (!shown) gfx_text(&font_small, 10, y, live_loaded ? T("(sin canales)") : T("Cargando..."), C_FAINT);
    { char vb[64]; snprintf(vb, sizeof(vb), "%s%s", T("No oficial \xc2\xb7 v"), TV_VERSION); gfx_text(&font_small, 10, SCR_H - 20, vb, C_FAINT); }
}

/* ---------------------------------------------------------------- inicio: grilla */
static int card_pos(int i, int *x, int *y) {
    *x = MX + (i % COLS) * (CW + CGAP_X);
    *y = GRID_Y + (i / COLS) * (CH + CGAP_Y) - scroll;
    return *y + CH >= GRID_Y && *y < SCR_H;
}

static int draw_card(const kstream_t *s, int x, int y, int focus) {
    int hov = ui_hover(x, y, CW, CH);
    int lift = hov || focus;
    int tx = x, ty = y;
    if (lift) { gfx_rrect(x, y, CW, TH, 8, C_ACCENT, 255); tx += 4; ty -= 4; }   /* efecto hover de Kick */
    const kimg_t *im = thumb_get(s->thumb);
    if (im) gfx_blit_scaled_round(im->px, im->w, im->h, tx, ty, CW, TH, 8);
    else placeholder(s, tx, ty, CW, TH, &font_big);
    live_pill(tx + 8, ty + 8);
    viewers_pill(tx + 8, ty + TH - 25, s->viewers, T(" espectadores"));
    if (s->mature) { gfx_rrect(tx + CW - 36, ty + 8, 28, 17, 4, C_LIVE, 255); gfx_text(&font_small, tx + CW - 31, ty + 9, "+18", 0xFFFFFF); }
    int my = y + TH + 8;
    avatar(s, s->avatar, x, my, 28, 0);
    gfx_text_fit(&font_bold, x + 36, my - 2, s->title[0] ? s->title : T("(sin t\xc3\xadtulo)"), C_TEXT, CW - 38);
    gfx_text_fit(&font_small, x + 36, my + 16, s->name, C_DIM, CW - 38);
    if (s->cat[0]) chip(x + 36, my + 32, s->cat, 0, CW - 40);
    return ui_click(x, y, CW, CH);
}

static int draw_more(int x, int y, int focus) {
    int hov = ui_hover(x, y, CW, TH);
    gfx_rrect(x, y, CW, TH, 8, hov || focus ? C_PANEL2 : C_PANEL, 255);
    gfx_rframe(x, y, CW, TH, 8, focus ? 2 : 1, focus ? C_ACCENT : C_LINE, 255);
    gfx_icon(IC_DOWN, x + CW / 2, y + TH / 2 - 14, 22, C_ACCENT);
    gfx_text_c(&font_bold, x + CW / 2, y + TH / 2 + 4, T("Mostrar m\xc3\xa1s"), C_TEXT);
    return ui_click(x, y, CW, TH);
}

enum { HA_NONE = 0, HA_OPEN, HA_MORE, HA_LANG, HA_REFRESH, HA_CAT };
static int h_act = HA_NONE, h_arg = 0;

static void ensure_visible(void) {
    int row = sel / COLS;
    int top = row * (CH + CGAP_Y), bot = top + CH;
    if (top < scroll_t) scroll_t = top;
    if (bot > scroll_t + GRID_H - 8) scroll_t = bot - GRID_H + 8;
}

static void draw_home(void) {
    int i;
    gfx_clear(C_BG);
    /* encabezado de la seccion */
    gfx_circle(MX + 5, HDR_Y + 10, 5, C_ACCENT, 255);
    text_bold(&font_bold, MX + 16, HDR_Y + 1, T("Canales en vivo"), C_TEXT);
    int lx = MX + 16 + gfx_text_w(&font_bold, T("Canales en vivo")) + 14;
    char lab[40]; snprintf(lab, sizeof(lab), T("Idioma: %s"), k_lang_name(k_lang));
    int lw = chip(lx, HDR_Y, lab, 1, 0);
    if (ui_click(lx, HDR_Y, lw, 20)) h_act = HA_LANG;
    if (ui_button(MX + MW - 92, HDR_Y - 2, 92, 24, T("Actualizar"), 0, BS_NORMAL, 0)) h_act = HA_REFRESH;
    /* chips de categoria */
    int cx = MX;
    if(active_category.id) {
        char label[160];snprintf(label,sizeof(label),T("%s - %d directos cargados"),active_category.name,live.n);
        gfx_text_fit(&font_small,MX,CHIP_Y,label,C_DIM,MW);
    }
    for (i = 0; !active_category.id && i <= ncats; i++) {
        const char *t = i ? cats[i - 1] : T("Todas");
        int w = gfx_text_w(&font_small, t) + 16;
        if (cx + w > MX + MW) break;
        chip(cx, CHIP_Y, t, cat_sel == i, 0);
        if (ui_click(cx, CHIP_Y, w, 20)) { h_act = HA_CAT; h_arg = i; }
        cx += w + 6;
    }
    /* grilla */
    int ncards = nflt + (live_more ? 1 : 0);
    int rows = (ncards + COLS - 1) / COLS;
    int content = rows * (CH + CGAP_Y);
    int maxs = content > GRID_H - 8 ? content - GRID_H + 8 : 0;
    if (scroll_t > maxs) scroll_t = maxs;
    if (scroll_t < 0) scroll_t = 0;
    scroll += (scroll_t - scroll) / 3;
    if (abs(scroll_t - scroll) < 3) scroll = scroll_t;
    gfx_clip(SB_W, GRID_Y - 6, SCR_W - SB_W, GRID_H + 6);
    for (i = 0; i < ncards; i++) {
        int x, y;
        if (!card_pos(i, &x, &y)) continue;
        u32 save = UI.down;
        if (in_ptr.y < GRID_Y - 6) UI.down &= ~WPAD_BUTTON_A;   /* el clic cae en los chips, no en la tarjeta tapada */
        int foc = i == sel && !in_ptr.valid;
        if (i < nflt) { const kstream_t *card = filtered_stream(i); if (card && draw_card(card, x, y, foc)) { h_act = HA_OPEN; h_arg = i; } }
        else if (draw_more(x, y, foc)) h_act = HA_MORE;
        UI.down = save;
    }
    gfx_noclip();
    if (!nflt) {
        const char *a = live_loaded ? (live_err[0] ? T("No se pudo cargar la lista") : T("No hay directos para este filtro")) : T("Cargando...");
        gfx_text_c(&font_bold, MX + MW / 2, GRID_Y + 110, a, C_DIM);
        if (live_err[0]) {
            char **ln; int n = ui_wrap(&font_small, live_err, MW - 40, &ln), k;
            for (k = 0; k < n && k < 4; k++) gfx_text_c(&font_small, MX + MW / 2, GRID_Y + 140 + k * 16, ln[k], C_FAINT);
            for (k = 0; k < n; k++) free(ln[k]);
            free(ln);
        }
        if (nhidden) gfx_text_c(&font_small, MX + MW / 2, GRID_Y + 210, T("(hay canales ocultos por el filtro +18/apuestas)"), C_FAINT);
    }
    if (maxs > 0) {
        int th = GRID_H * GRID_H / (content + 1), ty = GRID_Y + (GRID_H - th) * scroll / maxs;
        (void)th; (void)ty;   /* sin barra de desplazamiento (en TVs 16:9 se veia como una linea verde al costado de la grilla) */
        if (ui_hover(MX, SCR_H - 22, MW, 22) && scroll_t < maxs) scroll_t += 6;
        if (ui_hover(MX, GRID_Y - 4, MW, 14) && scroll_t > 0) scroll_t -= 6;
    }
    sidebar();
    int tb = topbar();
    if (tb) h_act = 100 + tb;
    if (k_last_mock && k_server_ok) {
        gfx_rrect(MX + 20, SCR_H - 30, MW - 40, 24, 6, C_WARN, 240);
        gfx_text_fit(&font_small, MX + 30, SCR_H - 26, k_notice[0] ? k_notice : T("DATOS DEMO (kick.com no respondi\xc3\xb3)"), C_DARK, MW - 60);
    }
    ui_draw_toast(SCR_H - 34);
}

/* ---------------------------------------------------------------- busqueda */
static int s_act = 0, s_arg = 0;
static int valid_slug(const char *s) {
    int i;
    if (!s[0] || strlen(s) > 40) return 0;
    for (i = 0; s[i]; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-') return 0;
    return 1;
}
static void draw_search(void) {
    int i, y0 = TOP_H + 50, rh = 50;
    gfx_clear(C_BG);
    char t[96]; snprintf(t, sizeof(t), T("Resultados para \"%s\""), search_q);
    text_bold(&font_bold, MX, TOP_H + 12, t, C_TEXT);
    int extra = valid_slug(search_q) ? 1 : 0;
    int n = results.n + extra, vis = (SCR_H - y0 - 30) / rh;
    if (rsel >= n) rsel = n ? n - 1 : 0;
    if (rsel < rscroll) rscroll = rsel;
    if (rsel >= rscroll + vis) rscroll = rsel - vis + 1;
    for (i = 0; i < vis && rscroll + i < n; i++) {
        int k = rscroll + i, y = y0 + i * rh;
        int foc = k == rsel && !in_ptr.valid, hov = ui_hover(MX, y, MW, rh - 6);
        gfx_rrect(MX, y, MW, rh - 6, 8, hov || foc ? C_PANEL2 : C_PANEL, 255);
        if (foc) gfx_rframe(MX, y, MW, rh - 6, 8, 2, C_ACCENT, 255);
        if (extra && k == 0) {
            gfx_rrect(MX + 10, y + 6, 32, 32, 8, C_ACCENT, 255);
            gfx_icon(IC_PLAY, MX + 26, y + 22, 14, C_DARK);
            char g[96]; snprintf(g, sizeof(g), T("Ir directo a kick.com/%s"), search_q);
            text_bold(&font_bold, MX + 54, y + 12, g, C_TEXT);
        } else {
            const kstream_t *s = &results.v[k - extra];
            avatar(s, s->avatar, MX + 8, y + 4, 36, s->live > 0);
            gfx_text_fit(&font_bold, MX + 54, y + 4, s->name, C_TEXT, MW - 170);
            if (s->verified) { int w = gfx_text_w(&font_bold, s->name); if (w < MW - 170) { gfx_circle(MX + 62 + w, y + 13, 7, C_ACCENT, 255); gfx_icon(IC_OK, MX + 62 + w, y + 13, 9, C_DARK); } }
            char f[48], v[24]; fmt_count(s->followers, v, sizeof(v)); snprintf(f, sizeof(f), T("%s seguidores"), v);
            gfx_text(&font_small, MX + 54, y + 23, f, C_FAINT);
            if (s->live > 0) live_pill(MX + MW - 80, y + 13);
            else chip(MX + MW - 80, y + 12, T("Offline"), 0, 0);
        }
        if (ui_click(MX, y, MW, rh - 6)) { s_act = 1; s_arg = k; }
        if (hov) rsel = k;
    }
    if (!n) gfx_text_c(&font_bold, MX + MW / 2, y0 + 80, search_err[0] ? search_err : T("Sin resultados"), C_DIM);
    gfx_text(&font_small, MX, SCR_H - 22, T("A: abrir canal   B: volver   1: nueva b\xc3\xbasqueda"), C_FAINT);
    sidebar();
    int tb = topbar();
    if (tb) s_act = 100 + tb;
    ui_draw_toast(SCR_H - 30);
}

/* Kick's existing channel response has no VOD list. This strip is explicitly LIVE recommendations. */
static void draw_recs(const char *slug,int x,int y,int w,int h,int clickable) {
    int k,tw=(w-3*12)/4;
    for(k=0;k<4;k++) {
        const kstream_t *r=recommendation(slug,k);if(!r)break;
        int xx=x+k*(tw+12);const kimg_t *im=thumb_get(r->thumb);
        if(im)gfx_blit_scaled_round(im->px,im->w,im->h,xx,y,tw,h,4);
        else gfx_rect(xx,y,tw,h,C_PANEL);
        gfx_text_fit(&font_small,xx,y+h+2,r->name,C_TEXT,tw);
        if(clickable&&ui_click(xx,y,tw,h+18))rec_pick=(int)(r-live.v);
    }
}
/* fila de VODs del canal (reemplaza "Otros directos"); pagina de a 4. */
static void draw_vod_row(int x, int y, int w, int h, int clickable) {
    int per = 4, k, tw = (w - 3 * 12) / 4;
    char d[24], dt[24], line[200];
    if (!vods_loaded) {
        gfx_text_fit(&font_small, x, y + h / 2 - 6, T("Cargando VODs..."), C_DIM, w);
        return;
    }
    if (!vods.n) {
        gfx_text_fit(&font_small, x, y + h / 2 - 6, vods_err[0] ? vods_err : T("Este canal no tiene VODs."), C_DIM, w);
        return;
    }
    int np = (vods.n + per - 1) / per;
    if (vod_row_pg >= np) vod_row_pg = np - 1;
    if (vod_row_pg < 0) vod_row_pg = 0;
    int i0 = vod_row_pg * per;
    for (k = 0; k < per && i0 + k < vods.n; k++) {
        const kvod_t *v = &vods.v[i0 + k];
        int xx = x + k * (tw + 12);
        const kimg_t *im = v->thumb[0] ? thumb_get(v->thumb) : NULL;
        if (im) gfx_blit_scaled_round(im->px, im->w, im->h, xx, y, tw, h, 4);
        else gfx_rect(xx, y, tw, h, C_PANEL);
        if (!v->playable) gfx_rect_a(xx, y, tw, h, 0x000000, 140);
        fmt_dur(v->duration, d, sizeof(d));
        int dw = gfx_text_w(&font_small, d) + 6;
        if (v->duration > 0) { gfx_rrect(xx + 2, y + 2, dw, 14, 3, 0x000000, 180); gfx_text(&font_small, xx + 5, y + 2, d, 0xFFFFFF); }
        fmt_date(v->created, dt, sizeof(dt));
        snprintf(line, sizeof(line), "%s%s%s", v->title[0] ? v->title : T("(sin t\xc3\xadtulo)"), dt[0] ? "  \xc2\xb7  " : "", dt);
        gfx_text_fit(&font_small, xx, y + h + 2, line, v->playable ? C_TEXT : C_FAINT, tw);
        if (clickable && ui_click(xx, y, tw, h + 16)) { vod_act = 1; vod_arg = i0 + k; }
    }
    if (np > 1) {
        char pgs[32]; snprintf(pgs, sizeof(pgs), T("P\xc3\xa1gina %d/%d"), vod_row_pg + 1, np);
        gfx_text(&font_small, x + w - gfx_text_w(&font_small, pgs), y - 16, pgs, C_FAINT);
        if (clickable) {
            if (vod_row_pg > 0 && ui_button(x + w - 70, y - 20, 28, 18, NULL, IC_PREV, BS_NORMAL, 0)) vod_row_pg--;
            if (vod_row_pg + 1 < np && ui_button(x + w - 36, y - 20, 28, 18, NULL, IC_NEXT, BS_NORMAL, 0)) vod_row_pg++;
        }
    }
}
static void draw_vods(void) {
    char line[240], d[24], dt[24];
    int cols = clip_cols(), per = clip_per_page(), k;
    int gap = 12, cw = (SCR_W - 24 - (cols - 1) * gap) / cols, th = cw * 9 / 16, chh = th + 46;
    int y0 = TOP_H + 50, pg = vods.n ? vod_sel / per : 0, np = vods.n ? (vods.n + per - 1) / per : 1;
    gfx_clear(C_BG);
    snprintf(line, sizeof(line), T("VODs de %s"), chan.name[0] ? chan.name : chan.slug);
    int bw = gfx_text_w(&font_bold, T("Volver")) + 46;
    text_bold(&font_title, 12, TOP_H + 8, line, C_TEXT);
    if (ui_button(SCR_W - 12 - bw, TOP_H + 10, bw, 26, T("Volver"), IC_BACK, BS_NORMAL, 0)) vod_act = 5;
    if (!vods.n) {
        char **ln; int n = ui_wrap(&font_bold, vods_err[0] ? vods_err : T("Este canal no tiene VODs."), SCR_W - 80, &ln), i;
        for (i = 0; i < n; i++) { gfx_text_c(&font_bold, SCR_W / 2, y0 + 100 + i * 20, ln[i], C_DIM); free(ln[i]); }
        free(ln);
        gfx_text_c(&font_small, SCR_W / 2, y0 + 110 + n * 20, T("B: volver"), C_FAINT);
    }
    for (k = pg * per; k < vods.n && k < (pg + 1) * per; k++) {
        const kvod_t *v = &vods.v[k];
        int i = k - pg * per, x = 12 + (i % cols) * (cw + gap), y = y0 + (i / cols) * (chh + 10);
        int foc = k == vod_sel && !in_ptr.valid, hov = ui_hover(x, y, cw, chh);
        const kimg_t *im = v->thumb[0] ? thumb_get(v->thumb) : NULL;
        if (im) gfx_blit_scaled_round(im->px, im->w, im->h, x, y, cw, th, 6);
        else { gfx_vgrad(x, y, cw, th, 0x1F3A14, C_BG2); gfx_icon(IC_PLAY, x + cw / 2, y + th / 2, 18, C_DIM); }
        if (!v->playable) {
            gfx_rect_a(x, y, cw, th, 0x000000, 150);
            const char *nb = T("no disponible"); int nw = gfx_text_w(&font_small, nb) + 10;
            gfx_rrect(x + cw - nw - 4, y + 4, nw, 17, 3, C_WARN, 230); gfx_text(&font_small, x + cw - nw + 1, y + 5, nb, C_DARK);
        }
        if (foc || hov) gfx_rframe(x - 3, y - 3, cw + 6, th + 6, 8, 3, C_ACCENT, 255);
        fmt_dur(v->duration, d, sizeof(d));
        int dw = gfx_text_w(&font_small, d) + 8;
        if (v->duration > 0) { gfx_rrect(x + 4, y + 4, dw, 17, 3, 0x000000, 180); gfx_text(&font_small, x + 8, y + 5, d, 0xFFFFFF); }
        fmt_date(v->created, dt, sizeof(dt));
        if (dt[0]) {
            int dtw = gfx_text_w(&font_small, dt) + 8;
            gfx_rrect(x + 4, y + th - 21, dtw, 17, 3, 0x000000, 180); gfx_text(&font_small, x + 8, y + th - 20, dt, 0xFFFFFF);
        }
        if (v->mature) { gfx_rrect(x + cw - 34, y + th - 21, 30, 17, 3, C_LIVE, 230); gfx_text(&font_small, x + cw - 29, y + th - 20, "+18", 0xFFFFFF); }
        gfx_text_fit(&font_bold, x, y + th + 4, v->title[0] ? v->title : T("(sin t\xc3\xadtulo)"), foc || hov ? C_ACCENT : (v->playable ? C_TEXT : C_FAINT), cw);
        { char ag[40]; fmt_ago(v->created, ag, sizeof(ag)); gfx_text_fit(&font_small, x, y + th + 24, ag[0] ? ag : dt, C_DIM, cw); }
        if (ui_click(x, y, cw, chh)) { vod_act = 1; vod_arg = k; }
        if (hov) vod_sel = k;
    }
    int fy = SCR_H - 26;
    if (vods.n) {
        char pgs[48]; snprintf(pgs, sizeof(pgs), T("P\xc3\xa1gina %d/%d"), pg + 1, np);
        int lw = gfx_text_w(&font_small, pgs);
        if (ui_button(SCR_W - 12 - 30, fy - 4, 30, 24, NULL, IC_NEXT, BS_NORMAL, 0)) vod_act = 4;
        gfx_text(&font_small, SCR_W - 50 - lw, fy, pgs, C_DIM);
        if (ui_button(SCR_W - 88 - lw, fy - 4, 30, 24, NULL, IC_PREV, BS_NORMAL, 0)) vod_act = 3;
        gfx_text_fit(&font_small, 12, fy, T("A: ver VOD   B: volver   -/+: p\xc3\xa1gina"), C_FAINT, SCR_W - 120 - lw);
    }
    int tb = topbar();
    if (tb) vod_act = 100 + tb;
    ui_draw_toast(SCR_H - 40);
}
static void draw_browse(void) {
    browse_sync();browse_edge_scroll();browse_visible();kc_status st;kc_status_get(&st);
    gfx_clear(C_BG);text_bold(&font_title,MX,TOP_H+10,T("Explorar categorías"),C_TEXT);
    char label[180];
    kc_group groups[24];int ng=kc_groups(groups,24,k_show_mature);const char *gn=T("Todos los grupos");
    for(int i=0;i<ng;i++)if(groups[i].id==browse_group)gn=groups[i].name;
    /* button widths follow the translated labels; the group button gives way if the row gets too long */
    int bw1=gfx_text_w(&font_bold,T("Buscar categoría"))+18,bw3=gfx_text_w(&font_bold,T("Actualizar"))+18,bw2=gfx_text_w(&font_bold,gn)+18;
    if(bw1<147)bw1=147; if(bw3<110)bw3=110; if(bw2<160)bw2=160;
    if(bw1+bw2+bw3+16>MW){bw2=MW-bw1-bw3-16;if(bw2<100)bw2=100;}
    if(ui_button(MX,84,bw1,25,T("Buscar categoría"),0,BS_NORMAL,0))b_act=2;
    if(ui_button(MX+bw1+8,84,bw2,25,gn,0,BS_NORMAL,0))b_act=3;
    if(ui_button(MX+bw1+bw2+16,84,bw3,25,T("Actualizar"),0,BS_NORMAL,0))b_act=4;
    if(st.running)snprintf(label,sizeof(label),T("Cargando: %d categorías / %d - página %d"),st.count,st.total,st.pages);
    else if(st.error[0]&&!st.limited)snprintf(label,sizeof(label),T("Carga parcial: %d de %d. 2 / Actualizar: reintentar"),st.count,st.total);
    else if(st.limited)snprintf(label,sizeof(label),T("%d de %d: límite Kick %d páginas - %d visibles"),st.count,st.total,st.pages,browse_n);
    else snprintf(label,sizeof(label),T("%d disponibles - %d visibles - por espectadores"),st.count,browse_n);
    gfx_text_fit(&font_small,MX,116,label,C_DIM,MW);
    int first=browse_top*BCOLS,last=first+BCOLS*2;
    for(int i=first;i<browse_n&&i<last;i++) {
        kc_category c;if(!kc_get(browse_ids[i],&c))continue;
        int x=MX+(i%BCOLS)*(BCW+12),y=140+(i/BCOLS-browse_top)*BCH;
        gfx_rrect(x-2,y-2,BCW+4,BCW+4,5,(i==bsel&&!in_ptr.valid)?C_ACCENT:C_PANEL,255);
        const kimg_t *im=thumb_get(c.art);
        if(im)gfx_blit_scaled_round(im->px,im->w,im->h,x,y,BCW,BCW,4);
        else {gfx_rect(x,y,BCW,BCW,C_PANEL2);gfx_text_fit(&font_small,x+6,y+BCW/2,"KICK",C_DIM,BCW-12);}
        gfx_text_fit(&font_small,x,y+BCW+4,c.name,C_TEXT,BCW);
        char count[24],line[64];fmt_count(c.viewers,count,sizeof(count));snprintf(line,sizeof(line),T("%s espectadores"),count);
        gfx_text_fit(&font_small,x,y+BCW+21,line,C_DIM,BCW);
        if(ui_click(x,y,BCW,BCH-6)){bsel=i;b_act=1;}
    }
    if(!browse_n)gfx_text_fit(&font_small,MX,175,st.running?T("Buscando categorías públicas..."):(st.error[0]&&!st.limited)?st.error:T("Sin resultados. Cambiá el grupo, la búsqueda o el filtro +18."),C_DIM,MW);
    /* sin barra de desplazamiento verde en Categorias */
    snprintf(label,sizeof(label),T("%d-%d de %d  A: canales  B: inicio  1: buscar  -: grupo arriba/abajo: mover"),browse_n?first+1:0,last<browse_n?last:browse_n,browse_n);
    gfx_text_fit(&font_small,MX,456,label,C_FAINT,MW);
    sidebar();int tb=topbar();if(tb)b_act=100+tb;
}
static void browse_search(void) {
    char q[64];snprintf(q,sizeof(q),"%s",browse_query);
    if(sui_text_input(T("Buscar categoría"),T("Buscá entre las categorías cargadas. Vacío: todas."),q,sizeof(q)-1)) {
        snprintf(browse_query,sizeof(browse_query),"%s",q);bsel=browse_top=0;browse_gen=-1;browse_sync();
    }
}
static void browse_groups_dialog(void) {
    kc_group groups[24];int n=kc_groups(groups,24,k_show_mature),pick=0;char *labels[25];labels[0]=T("Todos los grupos");
    for(int i=0;i<n;i++){labels[i+1]=groups[i].name;if(groups[i].id==browse_group)pick=i+1;}
    u32 result=sui_list(T("Grupos de Kick"),T("Grupos reales del catálogo público. A: elegir B: volver"),labels,n+1,&pick);
    if(result&WPAD_BUTTON_A){browse_group=pick?groups[pick-1].id:0;bsel=browse_top=0;browse_gen=-1;browse_sync();}
}
static void browse_open(void) {
    browse_sync();if(bsel<0||bsel>=browse_n)return;
    kc_category c;if(!kc_get(browse_ids[bsel],&c)||(!k_show_mature&&c.mature))return;
    active_category=c;cat_sel=sel=scroll=scroll_t=0;screen=SCR_HOME;load_live(1);
}
/* ---------------------------------------------------------------- pagina de canal */
static int c_act = 0, c_arg = 0;
#define PV_X 16
#define PV_Y 196
#define PV_W 256
#define PV_H 144
#define VX   12
#define VY   (PV_Y + PV_H + 24)
#define VTW  140
#define VTH  79
#define CF_CLIPS 10                 /* foco del boton Clips en la pagina de canal */
static void hover_slab(int x, int y, int w, int h, int o) {
    gfx_rect(x, y, w, h, C_ACCENT);
    gfx_tri(x, y, x + o, y - o, x + o, y, C_ACCENT);
    gfx_tri(x + w, y + h, x + w + o, y + h - o, x + w, y + h - o, C_ACCENT);
    gfx_rect(x + w, y - o, o, h, C_ACCENT);
    gfx_rect(x + o, y - o, w - o, o, C_ACCENT);
}

static void draw_channel(void) {
    const kstream_t *s = &chan;
    char v[24], line[160];
    gfx_clear(C_BG);
    /* banner */
    const kimg_t *bn = thumb_get(s->banner);
    if (bn) gfx_blit_scaled(bn->px, bn->w, bn->h, 0, TOP_H, SCR_W, 96);
    else gfx_vgrad(0, TOP_H, SCR_W, 96, gfx_mix(s->color, C_BG, 60), C_BG);
    gfx_vgrad(0, TOP_H + 56, SCR_W, 40, gfx_mix(C_BG, 0, 0), C_BG);
    /* cabecera */
    gfx_circle(16 + 32, TOP_H + 58 + 32, 35, C_BG, 255);
    avatar(s, s->avatar, 16, TOP_H + 58, 64, s->live > 0);
    int nx = 100, ny = TOP_H + 104;
    text_bold(&font_title, nx, ny, s->name, C_TEXT);
    int nw = gfx_text_w(&font_title, s->name) + 1;
    if (s->verified) { gfx_circle(nx + nw + 12, ny + 13, 8, C_ACCENT, 255); gfx_icon(IC_OK, nx + nw + 12, ny + 13, 10, C_DARK); nw += 24; }
    if (s->live > 0) live_pill(nx + nw + 8, ny + 6);
    else chip(nx + nw + 8, ny + 4, T("Offline"), 0, 0);
    fmt_count(s->followers, v, sizeof(v));
    snprintf(line, sizeof(line), T("%s seguidores%s"), v, s->mock ? T("   \xc2\xb7  [DEMO]") : "");
    gfx_text(&font_small, nx, ny + 30, line, C_DIM);
    const kimg_t *ca=thumb_get(s->catart);
    if(ca)gfx_blit_scaled_round(ca->px,ca->w,ca->h,568,146,48,48,4);
    /* vista previa */
    const kimg_t *th = thumb_get(s->thumb);
    if (th) gfx_blit_scaled_round(th->px, th->w, th->h, PV_X, PV_Y, PV_W, PV_H, 10);
    else if (s->live > 0) placeholder(s, PV_X, PV_Y, PV_W, PV_H, &font_big);
    else gfx_vgrad(PV_X, PV_Y, PV_W, PV_H, gfx_mix(s->color, C_BG, 40), C_BG);
    if (s->live > 0) {
        int hov = ui_hover(PV_X, PV_Y, PV_W, PV_H);
        gfx_rect_a(PV_X, PV_Y, PV_W, PV_H, 0x000000, hov ? 40 : 90);
        gfx_circle(PV_X + PV_W / 2, PV_Y + PV_H / 2, 30, C_ACCENT, 255);
        gfx_icon(IC_PLAY, PV_X + PV_W / 2 + 3, PV_Y + PV_H / 2, 26, C_DARK);
        live_pill(PV_X + 8, PV_Y + 8);
        viewers_pill(PV_X + 8, PV_Y + PV_H - 25, s->viewers, T(" espectadores"));
        if (ui_click(PV_X, PV_Y, PV_W, PV_H)) c_act = 1;
    } else {
        gfx_rect_a(PV_X, PV_Y, PV_W, PV_H, 0x000000, 150);
        gfx_text_c(&font_bold, PV_X + PV_W / 2, PV_Y + PV_H / 2 - 9, T("Sin transmisi\xc3\xb3n ahora"), C_DIM);
    }
    /* informacion */
    int ix = PV_X + PV_W + 16, iw = SCR_W - ix - 16, iy = PV_Y;
    gfx_rrect(ix, iy, iw, PV_H, 10, C_PANEL, 255);
    gfx_rframe(ix, iy, iw, PV_H, 10, 1, C_LINE, 255);
    {
        char **ln; int n = ui_wrap(&font_bold, s->live > 0 ? (s->title[0] ? s->title : T("(sin t\xc3\xadtulo)")) : (chan_err[0] ? chan_err : T("El canal no est\xc3\xa1 en vivo.")), iw - 24, &ln), k;
        for (k = 0; k < n && k < 2; k++) text_bold(&font_bold, ix + 12, iy + 10 + k * 19, ln[k], C_TEXT);
        int yy = iy + 14 + (n < 2 ? n : 2) * 19;
        for (k = 0; k < n; k++) free(ln[k]);
        free(ln);
        int cx = ix + 12;
        if (s->cat[0]) cx += chip(cx, yy, s->cat, 0, iw - 30) + 6;
        if (s->lang[0] && cx < ix + iw - 60) cx += chip(cx, yy, s->lang, 0, ix + iw - cx - 12) + 6;
        if (s->mature && cx < ix + iw - 40) { gfx_rrect(cx, yy, 34, 20, 10, C_LIVE, 255); gfx_text(&font_small, cx + 7, yy + 2, "+18", 0xFFFFFF); }
        yy += 28;
        if (s->live > 0) {
            char since[40]; fmt_since(s->start, since, sizeof(since));
            fmt_count(s->viewers, v, sizeof(v));
            gfx_circle(ix + 16, yy + 8, 4, C_LIVE, 255);
            snprintf(line, sizeof(line), T("%s espectadores%s%s"), v, since[0] ? "  \xc2\xb7  " : "", since);
            gfx_text_fit(&font_small, ix + 26, yy, line, C_DIM, iw - 36);
            yy += 20;
        }
        if (s->bio[0]) {
            n = ui_wrap(&font_small, s->bio, iw - 24, &ln);
            for (k = 0; k < n && yy + 15 < iy + PV_H - 76; k++, yy += 15) gfx_text(&font_small, ix + 12, yy, ln[k], C_FAINT);
            for (k = 0; k < n; k++) free(ln[k]);
            free(ln);
        }
    }
    if(ui_button(ix+10,PV_Y+PV_H-64,152,24,social_label(s->slug),IC_HEART,BS_ACCENT,chan_focus==3&&!in_ptr.valid))c_act=6;
    if(ui_button(ix+170,PV_Y+PV_H-64,152,24,T("Suscribirse"),0,BS_NORMAL,chan_focus==4&&!in_ptr.valid))c_act=7;
    /* Compact controls leave room for real live thumbnails below the player. */
    int by=PV_Y+PV_H-34;
    if(s->live>0&&ui_button(ix+10,by,90,28,T("Ver vivo"),IC_PLAY,BS_ACCENT,chan_focus==0&&!in_ptr.valid))c_act=1;
    if(ui_button(ix+108,by,110,28,k_server[0]?T("Modo"):T("Directo"),0,BS_NORMAL,chan_focus==1&&!in_ptr.valid))c_act=2;
    if(ui_button(ix+226,by,96,28,T("Volver"),IC_BACK,BS_NORMAL,chan_focus==2&&!in_ptr.valid))c_act=3;
    /* videos recientes: misma fila y cartas que TwichWii, acento verde de Kick */
    text_bold(&font_bold, VX, VY - 22, T("Videos recientes"), C_TEXT);
    { int cw = gfx_text_w(&font_small, T("Clips")) + 44; if (cw < 96) cw = 96;
      if (ui_button(SCR_W - 12 - cw, VY - 26, cw, 22, T("Clips"), IC_PLAY, BS_NORMAL, chan_focus == CF_CLIPS && !in_ptr.valid)) c_act = 8; }
    if (!vods.n) gfx_text(&font_small, VX + 150, VY - 21, vods_err[0] ? vods_err : T("(sin videos con miniatura disponible)"), C_FAINT);
    { int k, nv = vods.n < 4 ? vods.n : 4;
      for (k = 0; k < nv; k++) {
        const kvod_t *vd = &vods.v[k];
        int x = VX + k * (VTW + 16), yy = VY;
        int foc = (chan_focus == 6 + k && !in_ptr.valid), hov = ui_hover(x, yy - 6, VTW + 6, VTH + 26);
        int ox = x, oy = yy;
        if (foc || hov) { hover_slab(x, yy, VTW, VTH, 5); ox += 5; oy -= 5; }
        const kimg_t *im = thumb_get(vd->thumb);
        if (im) gfx_blit_scaled(im->px, im->w, im->h, ox, oy, VTW, VTH);
        else { gfx_vgrad(ox, oy, VTW, VTH, gfx_mix(C_ACCENT, C_BG, 160), C_BG); gfx_icon(IC_PLAY, ox + VTW / 2, oy + VTH / 2, 18, C_DIM); }
        if (!vd->playable) {
            gfx_rect_a(ox, oy, VTW, VTH, 0x000000, 150);
            const char *nb = T("no disponible"); int nw = gfx_text_w(&font_small, nb) + 10;
            if (nw + 8 < VTW) { int bx = ox + (VTW - nw) / 2, by = oy + VTH / 2 - 8; gfx_rrect(bx, by, nw, 17, 3, C_WARN, 230); gfx_text(&font_small, bx + 5, by + 1, nb, C_DARK); }
        }
        char d[24]; fmt_dur(vd->duration, d, sizeof(d));
        int dw = gfx_text_w(&font_small, d) + 8;
        gfx_rrect(ox + 4, oy + 4, dw, 17, 3, 0x000000, 180); gfx_text(&font_small, ox + 8, oy + 5, d, 0xFFFFFF);
        char ag[32]; fmt_ago(vd->created, ag, sizeof(ag));
        if (ag[0]) { int aw = gfx_text_w(&font_small, ag) + 8; gfx_rrect(ox + 4, oy + VTH - 21, aw, 17, 3, 0x000000, 180); gfx_text(&font_small, ox + 8, oy + VTH - 20, ag, 0xFFFFFF); }
        gfx_text_fit(&font_small, x, yy + VTH + 3, vd->title, foc || hov ? C_ACCENT : (vd->playable ? C_TEXT : C_FAINT), VTW + 4);
        if (ui_click(x, yy - 6, VTW + 6, VTH + 26)) { c_act = 5; c_arg = k; }
      }
    }
    int tb = topbar();
    if (tb) c_act = 100 + tb;
    ui_draw_toast(SCR_H - 30);
}

/* ---------------------------------------------------------------- clips */
static void draw_clips(void) {
    char line[240], v[24], d[24], ag[40];
    int cols = clip_cols(), per = clip_per_page(), k;
    int gap = 12, cw = (SCR_W - 24 - (cols - 1) * gap) / cols, th = cw * 9 / 16, chh = th + 46;
    int y0 = TOP_H + 50, pg = clips.n ? clip_sel / per : 0, np = clips.n ? (clips.n + per - 1) / per : 1;
    if (clips.more) np++;
    gfx_clear(C_BG);
    snprintf(line, sizeof(line), T("Clips de %s"), chan.name[0] ? chan.name : chan.slug);
    char pl[96]; snprintf(pl, sizeof(pl), T("Per\xc3\xado" "do: %s"), clip_period_name(clip_period));
    int bw = gfx_text_w(&font_bold, T("Volver")) + 46, pw = gfx_text_w(&font_bold, pl) + 24;
    text_bold(&font_title, 12, TOP_H + 8, line, C_TEXT);
    if (ui_button(SCR_W - 12 - bw, TOP_H + 10, bw, 26, T("Volver"), IC_BACK, BS_NORMAL, 0)) cl_act = 5;
    if (ui_button(SCR_W - 20 - bw - pw, TOP_H + 10, pw, 26, pl, 0, BS_NORMAL, 0)) cl_act = 2;
    if (!clips.n) {
        char **ln; int n = ui_wrap(&font_bold, clips_err[0] ? clips_err : T("Este canal no tiene clips en este per\xc3\xado" "do."), SCR_W - 80, &ln), i;
        for (i = 0; i < n; i++) { gfx_text_c(&font_bold, SCR_W / 2, y0 + 100 + i * 20, ln[i], C_DIM); free(ln[i]); }
        free(ln);
        gfx_text_c(&font_small, SCR_W / 2, y0 + 110 + n * 20, T("2: cambiar per\xc3\xado" "do   B: volver"), C_FAINT);
    }
    for (k = pg * per; k < clips.n && k < (pg + 1) * per; k++) {
        const kclip_t *c = &clips.v[k];
        int i = k - pg * per, x = 12 + (i % cols) * (cw + gap), y = y0 + (i / cols) * (chh + 10);
        int foc = k == clip_sel && !in_ptr.valid, hov = ui_hover(x, y, cw, chh);
        const kimg_t *im = c->thumb[0] ? thumb_get(c->thumb) : NULL;
        if (im) gfx_blit_scaled_round(im->px, im->w, im->h, x, y, cw, th, 6);
        else { gfx_vgrad(x, y, cw, th, 0x1F3A14, C_BG2); gfx_icon(IC_PLAY, x + cw / 2, y + th / 2, 18, C_DIM); }
        if (!c->playable) {
            gfx_rect_a(x, y, cw, th, 0x000000, 150);
            const char *nb = T("solo 1080p"); int nw = gfx_text_w(&font_small, nb) + 10;
            gfx_rrect(x + cw - nw - 4, y + 4, nw, 17, 3, C_WARN, 230); gfx_text(&font_small, x + cw - nw + 1, y + 5, nb, C_DARK);
        }
        if (foc || hov) gfx_rframe(x - 3, y - 3, cw + 6, th + 6, 8, 3, C_ACCENT, 255);
        fmt_dur(c->duration, d, sizeof(d));
        int dw = gfx_text_w(&font_small, d) + 8;
        gfx_rrect(x + 4, y + 4, dw, 17, 3, 0x000000, 180); gfx_text(&font_small, x + 8, y + 5, d, 0xFFFFFF);
        fmt_count(c->views, v, sizeof(v)); snprintf(line, sizeof(line), T("%s vistas"), v);
        int vw = gfx_text_w(&font_small, line) + 8;
        gfx_rrect(x + 4, y + th - 21, vw, 17, 3, 0x000000, 180); gfx_text(&font_small, x + 8, y + th - 20, line, 0xFFFFFF);
        if (c->mature) { gfx_rrect(x + 8 + vw, y + th - 21, 30, 17, 3, C_LIVE, 230); gfx_text(&font_small, x + 13 + vw, y + th - 20, "+18", 0xFFFFFF); }
        gfx_text_fit(&font_bold, x, y + th + 4, c->title[0] ? c->title : T("(sin t\xc3\xadtulo)"), foc || hov ? C_ACCENT : (c->playable ? C_TEXT : C_FAINT), cw);
        fmt_ago(c->created, ag, sizeof(ag));
        snprintf(line, sizeof(line), T("por %s"), c->creator[0] ? c->creator : "?");
        if (ag[0]) { int l = strlen(line); snprintf(line + l, sizeof(line) - l, "  \xc2\xb7  %s", ag); }
        gfx_text_fit(&font_small, x, y + th + 24, line, C_DIM, cw);
        if (ui_click(x, y, cw, chh)) { cl_act = 1; cl_arg = k; }
        if (hov) clip_sel = k;
    }
    int fy = SCR_H - 26;
    if (clips.n) {
        char pgs[48]; snprintf(pgs, sizeof(pgs), T("P\xc3\xa1gina %d/%d"), pg + 1, np);
        int lw = gfx_text_w(&font_small, pgs);
        if (ui_button(SCR_W - 12 - 30, fy - 4, 30, 24, NULL, IC_NEXT, BS_NORMAL, 0)) cl_act = 4;
        gfx_text(&font_small, SCR_W - 50 - lw, fy, pgs, C_DIM);
        if (ui_button(SCR_W - 88 - lw, fy - 4, 30, 24, NULL, IC_PREV, BS_NORMAL, 0)) cl_act = 3;
        gfx_text_fit(&font_small, 12, fy, T("A: ver clip   B: volver   -/+: p\xc3\xa1gina   2: per\xc3\xado" "do   (gris = solo 1080p)"), C_FAINT, SCR_W - 120 - lw);
    }
    int tb = topbar();
    if (tb) cl_act = 100 + tb;
    ui_draw_toast(SCR_H - 40);
}

/* ---------------------------------------------------------------- pantalla completa */
static unsigned char rowsrc[SCR_H];
#define OSD_TOP 60
#define OSD_BOT (SCR_H - 52)
static void draw_vu(int x, int y, int w, int h) {
    float l = tp_audio_level();
    int n = 16, i, bw = (w - (n - 1) * 2) / n;
    for (i = 0; i < n; i++) {
        int on = l * n > i;
        gfx_rrect(x + i * (bw + 2), y, bw, h, 2, on ? (i > 12 ? C_WARN : C_ACCENT) : C_PANEL2, 255);
    }
}
static void draw_osd(void) {
    const kstream_t *c = &pinfo;
    char s[240], v[24];
    gfx_vgrad(0, 0, SCR_W, OSD_TOP, 0x000000, gfx_mix(0x000000, C_BG2, 120));
    gfx_rect(0, OSD_BOT, SCR_W, SCR_H - OSD_BOT, C_BG2);
    gfx_rect(0, OSD_BOT, SCR_W, 1, 0x000000);
    avatar(c, c->avatar, 14, 12, 36, tp_state() == TP_PLAYING);
    text_bold(&font_bold, 62, 10, c->name, C_TEXT);
    int nw = gfx_text_w(&font_bold, c->name) + 1;
    if (watching_clip) chip(62 + nw + 10, 9, T("Clip"), 1, 0);
    else if (watching_vod) chip(62 + nw + 10, 9, T("VOD"), 1, 0);
    else if (tp_state() == TP_PLAYING) live_pill(62 + nw + 10, 11);
    gfx_text_fit(&font_small, 62, 32, c->title, C_DIM, 470);
    fmt_count(c->viewers, v, sizeof(v));
    if (watching_media()) { char vv[48]; snprintf(vv, sizeof(vv), T("%s vistas"), v); gfx_text(&font_small, SCR_W - 104 - gfx_text_w(&font_small, vv) + 92, 11, vv, C_TEXT); }
    else {
    gfx_circle(SCR_W - 96, 19, 4, C_LIVE, 255);
    gfx_text(&font_small, SCR_W - 88, 11, v, C_TEXT);
    }
    wordmark(SCR_W - 104, 26);
    if (tp_state() == TP_ERROR) snprintf(s, sizeof(s), T("Se cort\xc3\xb3: %s"), tp_error());
    else snprintf(s, sizeof(s), T("%s \xc2\xb7 %s \xc2\xb7 %.0f fps \xc2\xb7 vol %d%%"), tp_status(), k_server[0] ? pm_name(k_play_mode) : tp_mode_text(), tp_fps(), tp_volume() * 100 / 255);
    gfx_text_fit(&font_bold, 16, OSD_BOT + 8, s, C_TEXT, SCR_W-40);
    if (!watching_media() && !ui_toast_visible()) gfx_text_fit(&font_small, 16, OSD_BOT + 30, T("B: volver  +: pantalla  1: escribir  -: seguir  2: suscribir"), C_FAINT, SCR_W-310);
    if (!watching_media()) {
    if(ui_button(SCR_W-280,OSD_BOT+26,132,24,social_label(pinfo.slug),IC_HEART,BS_ACCENT,0))watch_social_pressed=1;
    if(ui_button(SCR_W-140,OSD_BOT+26,132,24,T("Suscribirse"),0,BS_NORMAL,0))watch_social_pressed=2;
    } else if (!ui_toast_visible()) {
        if (watching_clip) {
        char cb[200]; snprintf(cb, sizeof(cb), T("por %s"), cur_clip.creator[0] ? cur_clip.creator : "?");
        int l = strlen(cb); snprintf(cb + l, sizeof(cb) - l, "   \xc2\xb7   %s", T("B: volver   Izq/Der: volumen   A: mostrar/ocultar"));
        gfx_text_fit(&font_small, 16, OSD_BOT + 30, cb, C_DIM, SCR_W - 40);
        } else {
        gfx_text_fit(&font_small, 16, OSD_BOT + 30, T("B: volver   Izq/Der: volumen   A: mostrar/ocultar"), C_DIM, SCR_W - 40);
        }
    }
    ui_draw_toast(SCR_H);   /* en la barra inferior: el compositor solo muestra esas filas */
}

#define CHAT_X (gfx_widescreen()?SCR_W-240:448)
#define CHAT_W (SCR_W-CHAT_X)
/* Encuesta visible: Arriba/Abajo eligen la opcion y A abre el QR de la
   pagina del canal (el voto se completa en el celu). Sin encuesta, A y
   la cruceta siguen con su funcion normal (OSD, etc.). */
static int poll_handle(u32 *d, const char *slug) {
    kpoll_t p;
    if (!slug || !poll_get(&p) || p.n <= 0) return 0;
    if (poll_sel >= p.n) poll_sel = p.n - 1;
    if (poll_sel < 0) poll_sel = 0;
    if (*d & WPAD_BUTTON_UP) { if (poll_sel > 0) poll_sel--; *d &= ~WPAD_BUTTON_UP; }
    if (*d & WPAD_BUTTON_DOWN) { if (poll_sel < p.n - 1) poll_sel++; *d &= ~WPAD_BUTTON_DOWN; }
    if (*d & WPAD_BUTTON_A) {
        char opt[64];
        snprintf(opt, sizeof(opt), "%s", p.choice[poll_sel]);
        *d &= ~WPAD_BUTTON_A;
        social_poll_vote(slug, opt);
        return 1;
    }
    return 0;
}

/* Encuesta (v1.2) arriba del chat: caja + "Toca A para votar" debajo,
   todo dentro del tercio superior; desaparece sola al terminar. */
static int draw_poll_overlay(void) {
    kpoll_t p; char s[160], v[24];
    if (!poll_get(&p)) return 40;
    if (p.n > 0 && poll_sel >= p.n) poll_sel = p.n - 1;
    if (poll_sel < 0) poll_sel = 0;
    int x = CHAT_X + 4, w = CHAT_W - 8, y0 = 38, k;
    int title_h = font_bold.line_h, sub_h = font_small.line_h + 2, rowh = font_small.line_h + 2;
    int hint_h = font_small.line_h + 2, pad = 2;
    int maxh = SCR_H / 3 - y0 - hint_h;
    int fixed = title_h + sub_h + pad, nshow = p.n;
    if (nshow > 4) nshow = 4;
    if (nshow > POLL_MAXC) nshow = POLL_MAXC;
    while (nshow > 1 && fixed + nshow * rowh > maxh) nshow--;
    int h = fixed + nshow * rowh;
    int start = 0;
    if (poll_sel >= start + nshow) start = poll_sel - nshow + 1;
    if (start < 0) start = 0;
    gfx_rrect(x, y0, w, h, 6, C_PANEL, 245);
    gfx_rect(x, y0, 3, h, C_ACCENT);
    gfx_text_fit(&font_bold, x + 8, y0, p.title[0] ? p.title : T("Encuesta"), C_TEXT, w - 14);
    long sec = (p.remain_ms + 999) / 1000;
    fmt_count(p.total, v, sizeof(v));
    snprintf(s, sizeof(s), T("Encuesta \xc2\xb7 quedan %ld:%02ld \xc2\xb7 %s votos"), sec / 60, sec % 60, v);
    gfx_text_fit(&font_small, x + 8, y0 + title_h, s, C_ACCENT, w - 14 - (p.n > nshow ? 44 : 0));
    if (p.n > nshow) {
        char ind[20];
        snprintf(ind, sizeof(ind), "%s%d/%d", start + nshow < p.n ? "v " : "^ ", poll_sel + 1, p.n);
        int iw = gfx_text_w(&font_small, ind);
        gfx_text(&font_small, x + w - 10 - iw, y0 + title_h, ind, C_TEXT);
    }
    int best = 0; for (k = 1; k < p.n; k++) if (p.votes[k] > p.votes[best]) best = k;
    int ry = y0 + title_h + sub_h;
    for (k = 0; k < nshow; k++, ry += rowh) {
        int i = start + k, pct = p.total > 0 ? (int)((p.votes[i] * 100LL + p.total / 2) / p.total) : 0;
        int bw = (w - 16) * pct / 100, sel = (i == poll_sel);
        gfx_rrect(x + 8, ry, w - 16, rowh - 2, 3, sel ? C_ACCENT : C_PANEL2, 255);
        if (!sel && bw > 2) gfx_rrect(x + 8, ry, bw, rowh - 2, 3, i == best && p.total ? C_ACCENT2 : 0x3A4A3A, 255);
        if (sel) {
            gfx_rect(x + 6, ry - 2, w - 12, 1, C_TEXT);
            gfx_rect(x + 6, ry + rowh - 2, w - 12, 1, C_TEXT);
            gfx_rect(x + 6, ry - 2, 2, rowh + 1, C_TEXT);
            gfx_rect(x + w - 8, ry - 2, 2, rowh + 1, C_TEXT);
        }
        snprintf(s, sizeof(s), "%d%%", pct);
        int pw = gfx_text_w(&font_small, s);
        u32 tc = sel ? C_DARK : C_TEXT;
        gfx_text_fit(&font_small, x + 12, ry, p.choice[i], tc, w - 30 - pw);
        gfx_text(&font_small, x + w - 12 - pw, ry, s, tc);
    }
    gfx_text_fit(&font_small, x + 8, y0 + h + 2, T("Toc\xc3\xa1 A para votar"), C_FAINT, w - 14);
    gfx_rect(CHAT_X, y0 + h + hint_h - 2, CHAT_W, 1, C_LINE);
    return y0 + h + hint_h;
}
static void draw_chat_panel(void) {
    static tchat_t msgs[24];
    int n = chat_get(msgs, 24), i, k;
    chat_anim_begin();   /* la lista de emotes animados se arma de nuevo */
    gfx_rect(CHAT_X, 0, CHAT_W, SCR_H, C_BG2);
    gfx_rect(CHAT_X, 0, 1, SCR_H, 0x000000);
    text_bold(&font_small, CHAT_X + 10, 10, T("CHAT DEL DIRECTO"), C_TEXT);
    gfx_rect(CHAT_X, 34, CHAT_W, 1, C_LINE);
    int lim = draw_poll_overlay();
    { int real = 0; for (i = 0; i < n; i++) if (!msgs[i].sys) real++;
      if (!real || !chat_connected()) {
        const char *st = chat_status()[0] ? chat_status() : T("Esperando mensajes...");
        char **ln; int nn = ui_wrap(&font_small, st, CHAT_W - 20, &ln);
        int sh = 6 + (nn > 0 ? nn : 1) * 16, i2;
        gfx_rrect(CHAT_X + 4, lim, CHAT_W - 8, sh, 4, C_PANEL, 240);
        gfx_rect(CHAT_X + 4, lim, 3, sh, C_WARN);
        for (i2 = 0; i2 < nn; i2++) {
            gfx_text(&font_small, CHAT_X + 12, lim + 3 + i2 * 16, ln[i2], C_TEXT);
            free(ln[i2]);
        }
        free(ln);
        lim += sh + 2;
      }
    }
    int y = SCR_H - 106;   /* el chat baja hasta los 3 botones que quedan */
    const char *me = auth_ready() ? auth_login() : "";
    char at_me[72]; snprintf(at_me, sizeof(at_me), "@%s", me);
    for (i = n - 1; i >= 0 && y > lim; i--) {
        char buf[260];
        int nl_name = strlen(msgs[i].name);
        int rich = !msgs[i].sys && msgs[i].ne;   /* emotes como imagenes */
        if (msgs[i].sys) snprintf(buf, sizeof(buf), "%s", msgs[i].text);
        else snprintf(buf, sizeof(buf), "%s: %s", msgs[i].name, msgs[i].text);
        char **ln = NULL; int nl = 0;
        int hgt;
        if (rich) hgt = chat_rich(&font_small, CHAT_X + 9, 0, CHAT_W - 18, &msgs[i], msgs[i].color, C_TEXT, 0) + 4;
        else { nl = ui_wrap(&font_small, buf, CHAT_W - 18, &ln); hgt = nl * 15 + 4; }
        if (y - hgt < lim) { for (k = 0; k < nl; k++) free(ln[k]); free(ln); break; }
        y -= hgt;
        /* resaltado: mis mensajes (verde) y menciones a mi (ambar) */
        int mine = me[0] && !msgs[i].sys && !strcasecmp(msgs[i].name, me);
        int ment = me[0] && !msgs[i].sys && !mine && strcasestr(msgs[i].text, at_me);
        if (mine || ment) {
            gfx_rect(CHAT_X + 3, y - 1, CHAT_W - 6, hgt - 1, mine ? 0x173A12 : 0x3A2C0E);
            gfx_rect(CHAT_X + 3, y - 1, 3, hgt - 1, mine ? C_ACCENT : C_WARN);
        }
        if (rich) { chat_rich(&font_small, CHAT_X + 9, y, CHAT_W - 18, &msgs[i], msgs[i].color, C_TEXT, 1); continue; }
        for (k = 0; k < nl; k++) {
            int yy = y + k * 15;
            if (msgs[i].sys) gfx_text(&font_small, CHAT_X + 9, yy, ln[k], msgs[i].color ? msgs[i].color : C_FAINT);
            else if (k == 0 && nl_name && !strncmp(ln[k], msgs[i].name, nl_name)) {
                /* nombre en su color (negrita) + el resto en blanco */
                text_bold(&font_small, CHAT_X + 9, yy, msgs[i].name, msgs[i].color);
                gfx_text(&font_small, CHAT_X + 10 + gfx_text_w(&font_small, msgs[i].name), yy, ln[k] + nl_name, C_TEXT);
            } else gfx_text(&font_small, CHAT_X + 9, yy, ln[k], C_TEXT);
        }
        for (k = 0; k < nl; k++) free(ln[k]);
        free(ln);
    }
    /* el chat se escribe con 1 / Escribir; no hay herramientas de moderacion */
    if(ui_button(CHAT_X+8,SCR_H-98,CHAT_W-16,26,social_label(pinfo.slug),IC_HEART,BS_ACCENT,0))watch_social_pressed=1;
    if(ui_button(CHAT_X+8,SCR_H-66,CHAT_W-16,26,T("Suscribirse"),0,BS_NORMAL,0))watch_social_pressed=2;
    if(ui_button(CHAT_X+8,SCR_H-34,CHAT_W-16,26,T("Escribir"),IC_CHAT,BS_ACCENT,0))chat_write_pressed=1;
}
static int fs_osd_was = -1,fs_details_was=-1,last_chat_gen=-1;
static u64 fs_last_osd = 0, fs_last_full = 0;
static double fs_last_pts = -1;
static const tv_pic_t *fs_last_pic = NULL;
/* v1.3: si el video sufre (muchos descartes o pocos cuadros por segundo) los emotes animados del
   chat se congelan en su primer cuadro; vuelven a moverse tras 6 s tranquilos. Ventanas de 2 s. */
static void anim_strain_update(void) {
    static u64 t0 = 0, calm_t = 0, play_since = 0; static int d0 = 0, f0 = 0, was_play = 0;
    u64 now = gettime();
    int d = tp_dropped(), f = tp_frames();
    int playing = tp_state() == TP_PLAYING && tp_has_video();
    if (playing && !was_play) play_since = now;   /* acaba de entrar en TP_PLAYING (o volvio de un buffer) */
    was_play = playing;
    int warming = playing && play_since && ticks_to_millisecs(now - play_since) < 3000;
    int overlay = ui_overlay_open() || ui_overlay_recent(3000);   /* + 3 s de gracia: los descartes al volver de un QR no cuentan */
    /* primera vez, reinicio de contadores, overlay (QR, etc.) o ventana vieja (volvimos del overlay) */
    if (overlay || warming || !playing || !t0 || d < d0 || f < f0 || ticks_to_millisecs(now - t0) > 4000) {
        t0 = now; d0 = d; f0 = f;
        if (warming && chat_anim_frozen()) chat_anim_freeze(0);
        return;
    }
    if (ticks_to_millisecs(now - t0) < 2000) return;
    int dd = d - d0, ff = f - f0; double fps = tp_fps();
    int strained = playing && ((dd >= 6 && dd * 100 > ff * 15) || (ff > 0 && fps > 0.5 && fps < 12.0));
    t0 = now; d0 = d; f0 = f;
    if (strained) {
        calm_t = now;
        if (!chat_anim_frozen()) { chat_anim_freeze(1); dlog("chat: emotes animados en pausa (video: %d descartes / %d cuadros en 2 s, %.1f fps)", dd, ff, fps); }
    } else if (chat_anim_frozen() && (!playing || ticks_to_millisecs(now - calm_t) >= 6000)) {
        chat_anim_freeze(0); dlog("chat: emotes animados otra vez");
    }
}
static int watch_frame(int input) {
    const tv_pic_t *pic = curpic;
    int wide = gfx_widescreen();
    if(fs_details_was!=watch_details){fs_details_was=watch_details;fs_last_pic=NULL;fs_last_osd=0;fs_osd_was=-1;input=1;}
    if(watch_details) {

        int vw=CHAT_X,vh=vw*9/16,has=pic&&tp_has_video();u64 now=gettime();
        int ms=ticks_to_millisecs(now-fs_last_osd),g=chat_gen()+poll_gen()*7919;
        int dirty=input||(g!=last_chat_gen&&ms>=250)||ms>=(has?1000:100);
        if(dirty) {
            gfx_clear(C_BG);gfx_rect(0,0,vw,vh,0);
            if(!has) {
                const kimg_t *im=thumb_get(pinfo.thumb);
                if(im){gfx_blit_scaled(im->px,im->w,im->h,0,0,vw,vh);gfx_rect_a(0,0,vw,vh,0,150);}
                gfx_text_fit(&font_small,12,vh/2,tp_state()==TP_ERROR?tp_error():tp_status(),C_TEXT,vw-24);
            }
            draw_chat_panel();last_chat_gen=g;
            avatar(&pinfo,pinfo.avatar,12,vh+10,36,1);
            gfx_text_fit(&font_bold,60,vh+8,pinfo.name,C_TEXT,CHAT_X-74);
            gfx_text_fit(&font_small,60,vh+30,pinfo.title,C_DIM,CHAT_X-74);
            char st[180];snprintf(st,sizeof(st),T("%s / %.0f fps / vol %d%%"),tp_status(),tp_fps(),tp_volume()*100/255);
            if(!wide)gfx_text_fit(&font_small,12,vh+62,st,C_DIM,CHAT_X-24);
            /* sin botones extra en la columna del video (ya estan en el chat).
               Se recupera el espacio de las recomendaciones; el hint corto queda entero. */
            {
                /* misma tira de videos recientes que TwichWii (hasta 4 miniaturas) */
                const int status_y = vh + 62, status_bot = status_y + font_small.line_h, STATUS_GAP = 6;
                int compact = vh > 280, sy = compact ? status_bot + STATUS_GAP : vh + 112, sh = compact ? 32 : 54, k;
                int title_h = compact ? 0 : (font_small.line_h + 2);
                int legend_y = SCR_H - 20;
                if (sy + sh + title_h > legend_y - 4) {
                    sh = legend_y - 4 - title_h - sy;
                    if (sh < 20) sh = 20;
                }
                if (!compact) gfx_text(&font_small, 12, vh + 88, T("Videos recientes"), C_DIM);
                { int nv = vods.n < 4 ? vods.n : 4;
                  for (k = 0; k < nv; k++) {
                    int x = 12 + k * 108; const kimg_t *im = thumb_get(vods.v[k].thumb);
                    if (im) gfx_blit_scaled_round(im->px, im->w, im->h, x, sy, 100, sh, 3);
                    else gfx_rect(x, sy, 100, sh, C_PANEL);
                    if (!vods.v[k].playable) gfx_rect_a(x, sy, 100, sh, 0x000000, 150);
                    if (!compact && sy + sh + title_h <= legend_y) gfx_text_fit(&font_small, x, sy + sh + 3, vods.v[k].title, vods.v[k].playable ? C_DIM : C_FAINT, 102);
                  }
                }
                gfx_text_fit(&font_small, 12, SCR_H - 16,
                    T("B:canal  +/-:vol  +:full  1:escribir  -:seguir  2:suscribir"),
                    C_FAINT, CHAT_X - 24);
            }
            gfx_ui_cache_rows(0,SCR_H);fs_last_osd=now;
        }
        /* emotes animados: sólo sus filas, sin redibujar el panel (<=12,5 cuadros/s) */
        anim_strain_update();   /* v1.3 */
        int anim=!dirty&&chat_anim_tick()>0;
        int newpic=has&&(pic!=fs_last_pic||pic->pts!=fs_last_pts);
        if(!newpic&&!dirty&&!anim)return 0;
        if(has){fs_last_pic=pic;fs_last_pts=pic->pts;}
        memset(rowsrc,1,sizeof(rowsrc));gfx_composite(has?pic:NULL,0,0,vw,vh,rowsrc);return 1;
    }
    int vw = SCR_W, vh = wide ? SCR_H : 360, vy = (SCR_H - vh) / 2;
    chat_anim_reset();   /* chat oculto: nada que animar */
    int osd = ticks_to_millisecs(gettime() - osd_t) < 5000 || tp_state() != TP_PLAYING;
    u64 now = gettime();
    if (!pic || !tp_has_video()) {
        if (!input && ticks_to_millisecs(now - fs_last_full) < 33) return 0;
        fs_last_full = now;
        gfx_clear(0x000000);
        const kimg_t *th = thumb_get(pinfo.thumb);
        if (th) { gfx_blit_scaled(th->px, th->w, th->h, 0, 60, SCR_W, 360); gfx_rect_a(0, 60, SCR_W, 360, 0, 150); }
        if (tp_state() == TP_PLAYING && !tp_has_video()) {
            gfx_text_c(&font_bold, SCR_W / 2, 230, T("Solo audio"), C_DIM);
            draw_vu(SCR_W / 2 - 120, 260, 240, 14);
        } else if (tp_state() != TP_ERROR) {
            ui_spinner(SCR_W / 2, 230, 18);
            gfx_text_c(&font_small, SCR_W / 2, 262, tp_status(), C_DIM);
        }
        draw_osd();
        gfx_ui_cache_rows(0, SCR_H);
        gfx_composite(NULL, 0, 0, 0, 0, NULL);
        fs_osd_was = -1;
        return 1;
    }
    int osd_dirty = 0;
    if (osd && (osd != fs_osd_was || input || ticks_to_millisecs(now - fs_last_osd) >= 250)) {
        gfx_rect(0, 0, SCR_W, OSD_TOP, 0); gfx_rect(0, OSD_BOT, SCR_W, SCR_H - OSD_BOT, 0);
        draw_osd();
        gfx_ui_cache_rows(0, OSD_TOP);
        gfx_ui_cache_rows(OSD_BOT, SCR_H);
        fs_last_osd = now; osd_dirty = 1;
    }
    if (osd != fs_osd_was) osd_dirty = 1;
    fs_osd_was = osd;
    int newpic = pic != fs_last_pic || pic->pts != fs_last_pts;
    if (!newpic && !osd_dirty) return 0;
    fs_last_pic = pic; fs_last_pts = pic->pts;
    memset(rowsrc, 0, sizeof(rowsrc));
    if (osd) { memset(rowsrc, 2, OSD_TOP); memset(rowsrc + OSD_BOT, 2, SCR_H - OSD_BOT); }   /* v1.2: 2 tambien en 4:3 (con 1 la barra quedaba en negro) */
    gfx_composite(pic, 0, vy, vw, vh, rowsrc);
    return 1;
}

/* ---------------------------------------------------------------- ajustes */
/* Help and About are translated paragraph by paragraph (i18n.c: tr_join). */
static const char *const help_parts[] = {
    "CONTROLES\n",
    "Puntero + A: elegir tarjeta, chip o bot\xc3\xb3n.  Cruceta: moverse por la grilla.\n",
    "1: buscar (teclado en pantalla).  2: actualizar.  -: cambiar idioma.  B: ajustes / volver.\n",
    "Viendo un directo: B vuelve al canal, Izq/Der volumen, A muestra la barra, + cambia pantalla completa/chat, -: seguir, 2: suscribirse.  HOME: salir.\n",
    "Tambi\xc3\xa9n sirven el Classic Controller, el mando de GameCube y un teclado USB.\n\n",
    "EXPLORAR CATEGORIAS\n",
    "+ o Cat.: catálogo de Kick. Cruceta: scroll; A: directos de esa categoría. 1: buscar entre las categorías cargadas; -: grupos reales; 2: actualizar.\n",
    "Las portadas se cargan solo al verlas. El proveedor limita la cantidad de páginas: la barra informa el total disponible y cualquier carga parcial.\n\n",
    "IDIOMA\n",
    "Ajustes > Idioma de la interfaz (Language). Se elige solo seg\xc3\xban el idioma de la consola y se guarda en la SD/USB.\n\n",
    "SERVIDOR COMPANION (recomendado)\n",
    "En una PC de tu misma red corr\xc3\xa9: python3 kickwii_server.py  y pon\xc3\xa9 su IP en Ajustes > Servidor ",
    "(se guarda en sd:/apps/KickWii/server.txt). Con el servidor ten\xc3\xa9s miniaturas, avatares, ",
    "video por HTTP sin TLS (Proxy 360p) o transcodificado a 270p con ffmpeg.\n\n",
    "SIN SERVIDOR\n",
    "La Wii descarga miniaturas, avatares, categorías y banners por HTTPS. Video hasta 360p; chat público WSS de solo lectura, sin listado VOD. ",
    "Tolera minutos de diferencia del reloj; conserva la fecha aproximada correcta.\n\n",
    "FILTRO\n",
    "Por defecto se ocultan los canales +18 y las categor\xc3\xad" "as de apuestas/casino.",
    NULL };
static const char *const about_parts[] = {
    " - cliente NO OFICIAL de kick.com hecho por fans.\n\n",
    "NO est\xc3\xa1 afiliado, autorizado ni respaldado por Kick (Kick Streaming Pty Ltd) ni por Nintendo. ",
    "\"Kick\" es marca de sus due\xc3\xb1os y se usa solo para decir con qu\xc3\xa9 servicio funciona. ",
    "El \xc3\xad" "cono es arte propio.\n\n",
    "Solo muestra transmisiones en vivo p\xc3\xba" "blicas y gratuitas, igual que kick.com sin iniciar sesi\xc3\xb3n. ",
    "Tiene login OAuth opcional para escribir; no accede a contenido pago. Los contenidos pertenecen a sus creadores.\n\n",
    "M\xc3\xbasica de la intro: \"Clair de lune\" (Suite bergamasque) de Claude Debussy, piano: Laurens Goedhart (2011), ",
    "dominio p\xc3\xba" "blico (Public Domain Mark), v\xc3\xad" "a Wikimedia Commons. Recortada a 45 s y comprimida.\n\n",
    "Software: FFmpeg/libavcodec/libavformat (LGPL 2.1), libcurl, mbedTLS, zlib, libogc, fuente DejaVu Sans, fuente Noto Sans CJK (subconjunto, SIL OFL 1.1). ",
    "Imagen de carga (intro y banner del canal): la eligi\xc3\xb3 el usuario (wordmark KICK pixelado sobre negro).",
    NULL };
static char help_buf[6144], about_buf[4096];
static const char *help_text(void) { tr_join(help_buf, sizeof(help_buf), help_parts); return help_buf; }
static const char *about_text(void) {
    int n = snprintf(about_buf, sizeof(about_buf), "KickWii " TV_VERSION);
    tr_join(about_buf + n, sizeof(about_buf) - n, about_parts);
    return about_buf;
}

static void edit_server(void) {
    char b[80];
    const char *s = k_server;
    if (!strncmp(s, "http://", 7)) s += 7;
    snprintf(b, sizeof(b), "%s", s);
    if (!sui_text_input(T("Servidor companion"), T("IP de la PC con kickwii_server.py, ej: 192.168.0.10 8787 (espacio = ':'). Vac\xc3\xad" "o = directo a kick.com"), b, sizeof(b) - 1)) return;
    char *p = b; while (*p == ' ') p++;
    int n = strlen(p); while (n && p[n - 1] == ' ') p[--n] = 0;
    char *sp = strchr(p, ' '); if (sp) { *sp = ':'; }
    if (!*p) k_server[0] = 0;
    else snprintf(k_server, sizeof(k_server), "http://%s%s", p, strchr(p, ':') ? "" : ":8787");
    cfg_save();
    thumbs_flush();
    check_server();
    load_live(1);
}


static const char *display_title(void) { return T("Tipo de pantalla"); }
static const char *display_choice(int mode) {
    static const char *const c[] = { "Autom\xc3\xa1tico (seg\xc3\xban la Wii)", "4:3 (pantalla cuadrada)", "16:9 (pantalla plana/panor\xc3\xa1mica)" };
    if (mode < 0 || mode > 2) mode = 0;
    return T(c[mode]);
}
static void display_settings(void) {
    int choice=gfx_aspect_mode();
    char *items[3]={(char *)display_choice(0),(char *)display_choice(1),(char *)display_choice(2)};
    u32 r=sui_list(display_title(),T("A: aplicar   B: volver"),items,3,&choice);
    if(r==WPAD_BUTTON_HOME){quit=1;return;}
    if(r!=WPAD_BUTTON_A)return;
    gfx_set_aspect(choice);cfg_save();
    sel=scroll=scroll_t=bsel=0;
}

/* Interface language selector: each language is shown in its own language. */
static void language_settings(void) {
    char *items[LANG_COUNT];
    int choice = ui_lang, i;
    for (i = 0; i < LANG_COUNT; i++) items[i] = (char *)lang_native_name(i);
    u32 r = sui_list(T("Idioma de la interfaz"), T("A: aplicar   B: volver"), items, LANG_COUNT, &choice);
    if (r == WPAD_BUTTON_HOME) { quit = 1; return; }
    if (r != WPAD_BUTTON_A) return;
    if (choice != ui_lang) {
        char b[32];
        i18n_set(choice);
        ui_lang_explicit = 1;
        if (!sh_cfg_read("idioma.txt", b, sizeof(b))) k_lang_default_from_ui();   /* stream filter follows until the user picks one */
        cfg_save();
        thumbs_flush();
        sel = scroll = scroll_t = bsel = rsel = rscroll = 0;
        if (screen == SCR_HOME) load_live(1);
    }
}

static void settings(void) {
    int sel_i = 0;
    while (!quit) {
        char it[11][160];
        char *items[11];
        int i;
        snprintf(it[0], 160, T("Servidor companion\n%s"), k_server[0] ? k_server : T("ninguno: miniaturas directas (si Kick permite)"));
        snprintf(it[1], 160, T("Modo de video\n%s"), k_server[0] ? pm_name(k_play_mode) : T("Directo (sin servidor, 360p HTTPS)"));
        snprintf(it[2], 160, T("Idioma de la lista\n%s"), k_lang_name(k_lang));
        snprintf(it[3], 160, T("Filtro +18 / apuestas\n%s"), k_show_mature ? T("Desactivado (se muestra todo)") : T("Activado (recomendado)"));
        snprintf(it[4], 160, T("Probar conexi\xc3\xb3n\n%s"), !k_server[0] ? T("modo directo") : (k_server_ok ? T("\xc3\xbaltima prueba: OK") : T("\xc3\xbaltima prueba: sin respuesta")));
        snprintf(it[5], 160, T("Ayuda"));
        snprintf(it[6], 160, T("Acerca de (no oficial)"));
        snprintf(it[7], 160, T("Salir al Homebrew Channel"));
        snprintf(it[8], 160, "%s\n%s", display_title(), display_choice(gfx_aspect_mode()));
        snprintf(it[9],160,T("Cuenta / Iniciar sesi\xc3\xb3n\n%s"),auth_status());
        snprintf(it[10],160,"%s\n%s",T("Idioma de la interfaz"),lang_native_name(ui_lang));
        items[0]=it[10];
        items[1]=it[8];
        for (i=0;i<8;i++)items[i+2]=it[i];
        items[10]=it[9];
        u32 r = sui_list(T("Ajustes"), T("A: elegir   B: volver"), items, 11, &sel_i);
        if (r == WPAD_BUTTON_HOME) { quit = 1; return; }
        if (r != WPAD_BUTTON_A) return;
        switch (sel_i==0?10:sel_i==10?9:sel_i==1?8:sel_i-2) {
        case 10: language_settings(); break;
        case 9: chat_stop();if(auth_has_session())account_screen();else{auth_screen();if(auth_ready())account_screen();}thumbs_pause(0);break;
        case 8: display_settings(); break;
        case 0: edit_server(); break;
        case 1: k_play_mode = (k_play_mode + 1) % PM_N; cfg_save(); break;
        case 2: next_language(); load_live(1); break;
        case 3:
            if (!k_show_mature) {
                if (!sui_confirm(T("Filtro"), T("\xc2\xbfMostrar canales +18 y de apuestas/casino? Solo para adultos."))) break;
                k_show_mature = 1;
            } else k_show_mature = 0;
            cat_sel = sel = scroll = scroll_t = 0;
            cfg_save(); rebuild_filter(); break;
        case 4: check_server(); if (k_server_ok) ui_toast(T("Servidor OK")); break;
        case 5: sui_text_view(T("Ayuda"), T("A/B: volver"), help_text()); break;
        case 6: sui_text_view(T("Acerca de"), T("A/B: volver"), about_text()); break;
        case 7: quit = 1; return;
        }
    }
}

/* ---------------------------------------------------------------- prueba automatica (Dolphin) */
#ifdef AUTOTEST
static u64 at_ts = 0;
static int at_step = 0;
static int at_ms(void) { return (int)ticks_to_millisecs(gettime() - at_ts); }
static void at_stats(void) {
    static u64 last = 0;
    {   /* memoria cada 10 s (mallinfo + arenas + imagenes/animaciones) */
        static u64 mlast = 0; static int pc0 = 0; static unsigned r0 = 0, t0a = 0;
        if (atlog && (!mlast || ticks_to_millisecs(gettime() - mlast) >= 10000)) {
            char mm[300]; unsigned rr, tt; thumbs_mem(mm, sizeof mm); chat_anim_stats(&rr, &tt);
            int el = mlast ? (int)ticks_to_millisecs(gettime() - mlast) : 1;
            LOG("mem: t=%us %s | vis_anim=%d anim_ticks/s=%.1f anim_px/s=%.0f presents/s=%.1f video_fps=%.1f screen=%d",
                (unsigned)ticks_to_secs(gettime() - t_start), mm, chat_anim_count(), (tt - t0a) * 1000.0 / el, (rr - r0) * 1000.0 / el,
                (gfx_present_count - pc0) * 1000.0 / el, tp_fps(), screen);
            mlast = gettime(); pc0 = gfx_present_count; r0 = rr; t0a = tt;
        }
    }
    if (!atlog || screen != SCR_WATCH || ticks_to_millisecs(gettime() - last) < 2000) return;
    char st[200]; tp_stats(st, sizeof(st));
    last = gettime();
    tchat_t msgs[1];int n=chat_get(msgs,1);
    LOG("watch: state=%d %s | frames=%d audio=%d video=%d | %s | chat=[%s] %s: %s | err=%s",tp_state(),tp_status(),tp_frames(),tp_has_audio(),tp_has_video(),st,chat_status(),n?msgs[0].name:"",n?msgs[0].text:"",tp_error());
}
static void at_next(void) { at_step++; at_ts = gettime(); LOG("step %d (screen %d)", at_step, screen); }
static void at_ptr(int x, int y) { in_set_ptr(x, y, 1); }
static void at_type(const char *s) { while (*s) in_inject_key(*s++); }
static int at_wait(int scr, int ms) { return screen == scr && at_ms() > ms; }
u32 at_hook(void) {
    u32 b = 0;
    if (!at_ts) at_ts = gettime();
    if (at_block) { at_ts = gettime(); return 0; }   /* el tiempo de espera cuenta desde que termina el pedido */
#ifdef AUTOTEST_LANGUAGE
    static int phase=0, cycles=0, moves=0;
    if (phase==0 && live_loaded && at_ms()>15000) {
        in_set_ptr(MX+16+gfx_text_w(&font_bold,"Canales en vivo")+24,HDR_Y+10,1); phase=1; at_next();
    } else if (phase==1 && at_ms()>600) {
        LOG("LANG click %d before=%s n=%d filter=%d",cycles+1,k_langs[k_lang],live.n,nflt);
        b=(cycles%2) ? WPAD_BUTTON_MINUS : WPAD_BUTTON_A;
        phase=2;at_next();
    } else if (phase==2 && at_ms()>8000) {
        LOG("LANG stable %d language=%s n=%d filter=%d pending=%d error=%s",cycles+1,k_langs[k_lang],live.n,nflt,thumbs_pending(),live_err);
        in_set_ptr(0,0,0);phase=3;moves=0;at_next();
    } else if (phase==3 && at_ms()>320) {
        b=WPAD_BUTTON_DOWN;at_next();if(++moves==8){phase=4;moves=0;}
    } else if (phase==4 && at_ms()>320) {
        b=WPAD_BUTTON_UP;at_next();if(++moves==8){phase=5;}
    } else if (phase==5 && at_ms()>1800) {
        if(++cycles>=12){phase=6;b=WPAD_BUTTON_2;at_next();}
        else {phase=1;in_set_ptr(MX+16+gfx_text_w(&font_bold,"Canales en vivo")+24,HDR_Y+10,1);at_next();}
    } else if (phase==6 && at_ms()>8000) {
        LOG("LANG PASS: 12 changes, 3 complete cycles, 192 scroll inputs, refresh; language=%s n=%d filter=%d",k_langs[k_lang],live.n,nflt);
        quit=1;at_next();
    }
#elif defined(AUTOTEST_HOMEKEY)
    /* HOME en la pantalla de categorias (o en el inicio con HK_STAY_HOME) */
    switch(at_step){
#ifdef HK_STAY_HOME
    case 0: if(at_wait(SCR_HOME,14000)){at_next();LOG("homekey: inicio, inyecto HOME");b=WPAD_BUTTON_HOME;}break;
#else
    case 0: if(at_wait(SCR_HOME,9000)){at_next();browse_enter();LOG("homekey: pantalla categorias");}break;
    case 1: if(at_wait(SCR_BROWSE,8000)){at_next();LOG("homekey: inyecto HOME");b=WPAD_BUTTON_HOME;}break;
#endif
    case 2: if(at_ms()>15000){at_next();quit=1;}break;
    }
#elif defined(AUTOTEST_PICKER)
    /* selector de emotes en el teclado del chat; el envio es SEND_DRYRUN (no sale nada) */
    switch(at_step){
    case 0: if(at_wait(SCR_HOME,8000)){at_next();open_channel(NULL,AT_CHAN);}break;
    case 1: if(at_wait(SCR_CHAN,6000)){at_next();start_watch();}break;
    case 2: if(at_wait(SCR_WATCH,25000)){at_next();LOG("picker: abrir teclado");at_ptr(6,474);b=WPAD_BUTTON_1;}break;
    case 3: if(at_ms()>3000){at_next();at_type("hola ");}break;
    case 4: if(at_ms()>1500){at_next();LOG("picker: tecla 2 -> grilla");b=WPAD_BUTTON_2;}break;
    case 5: if(at_ms()>14000){at_next();LOG("picker: shot grilla canal (t=%.0f)",ticks_to_millisecs(gettime()-t_start)/1000.0);}break;
    case 6: if(at_ms()>4000){at_next();b=WPAD_BUTTON_PLUS;LOG("picker: + -> grupo siguiente");}break;
    case 7: if(at_ms()>1500){at_next();b=WPAD_BUTTON_PLUS;}break;
    case 8: if(at_ms()>9000){at_next();LOG("picker: shot grilla globales (t=%.0f)",ticks_to_millisecs(gettime()-t_start)/1000.0);}break;
    case 9: if(at_ms()>3000){at_next();b=WPAD_BUTTON_RIGHT;}break;
    case 10: if(at_ms()>600){at_next();at_ptr((SCR_W-600)/2+20+3*50+24,30+102+50+24);LOG("picker: puntero sobre la celda 4 de la fila 2");}break;
    case 11: if(at_ms()>1200){at_next();b=WPAD_BUTTON_A;LOG("picker: A (puntero) -> insertar");}break;
    case 12: if(at_ms()>2500){at_next();at_ptr(6,474);at_type("y ");}break;
    case 13: if(at_ms()>1500){at_next();b=WPAD_BUTTON_2;}break;
    case 14: if(at_ms()>5000){at_next();b=WPAD_BUTTON_MINUS;}break;   /* grupo anterior: Canal */
    case 15: if(at_ms()>4000){at_next();b=WPAD_BUTTON_A;}break;
    case 16: if(at_ms()>4000){at_next();LOG("picker: shot vista previa (t=%.0f)",ticks_to_millisecs(gettime()-t_start)/1000.0);}break;
    case 17: if(at_ms()>4000){at_next();b=WPAD_BUTTON_PLUS;LOG("picker: + -> Listo");}break;
    case 18: if(at_ms()>2500){at_next();b=WPAD_BUTTON_A;LOG("picker: A -> Enviar (dry run)");}break;
    case 19: if(at_ms()>5000){at_next();LOG("picker end status=%s",auth_status());quit=1;}break;
    }
#elif defined(AUTOTEST_RC16)
    /* panel del chat + pruebas del vigilante (GUARD_TEST) */
    switch(at_step){
    case 0: if(at_wait(SCR_HOME,8000)){at_next();open_channel(NULL,AT_CHAN);}break;
    case 1: if(at_wait(SCR_CHAN,6000)){at_next();start_watch();}break;
    case 2: if(at_wait(SCR_WATCH,40000)){at_next();LOG("shot panel (t=%.0f) chat=%s",ticks_to_millisecs(gettime()-t_start)/1000.0,chat_status());}break;
#ifdef GUARD_TEST_CHAT
    case 3: if(at_ms()>5000){at_next();LOG("hilo del chat -> recv bloqueante (simula socket de IOS colgado)");
#ifndef CHAT_NOSTUCK
chat_test_stuck();
#endif
}break;
    case 4: if(at_ms()>4000){at_next();u64 t0=gettime();LOG("chat_stop() desde el hilo principal...");chat_stop();LOG("chat_stop() volvio en %u ms",(unsigned)ticks_to_millisecs(gettime()-t0));}break;
    case 5: if(at_ms()>3000){at_next();LOG("chat_start()");chat_start(&pinfo);}break;
    case 6: if(at_ms()>30000){at_next();tchat_t m[1];int n=chat_get(m,1);LOG("chat despues: %s | ultimo=%s: %s",chat_status(),n?m[0].name:"",n?m[0].text:"");quit=1;}break;
#elif defined(GUARD_TEST)
    case 3: if(at_ms()>5000){at_next();LOG("bloqueo simulado del hilo principal (esperando HOME de xdotool)");guard_test_hang(1);}break;
#else
    case 3: if(at_ms()>20000){at_next();quit=1;}break;
#endif
    }
#elif defined(AUTOTEST_SOAK)
    /* soak de memoria: canal con chat real + 3 emotes animados distintos cada 2,5 s */
    switch(at_step){
    case 0: if(at_wait(SCR_HOME,8000)){at_next();open_channel(NULL,AT_CHAN);}break;
    case 1: if(at_wait(SCR_CHAN,6000)){at_next();start_watch();}break;
    case 2: if(at_wait(SCR_WATCH,2500)){static int k=0;static u64 s0=0;if(!s0)s0=gettime();at_ts=gettime();chat_test_soak(k++);
             if(ticks_to_millisecs(gettime()-s0)>=(u64)AT_SOAK_MIN*60000){LOG("soak end k=%d",k);at_next();quit=1;}}break;
    }
#elif defined(AUTOTEST_EMOTES)
    switch(at_step){
    case 0: if(at_wait(SCR_HOME,8000)){at_next();open_channel(NULL,AT_CHAN);}break;
    case 1: if(at_wait(SCR_CHAN,6000)){at_next();start_watch();}break;
    case 2: if(at_wait(SCR_WATCH,6000)){at_next();chat_test_inject();LOG("emotes: mensajes de prueba inyectados");}break;
    case 3: if(at_wait(SCR_WATCH,12000)){static int k=0;at_ts=gettime();chat_test_inject();if(++k>=12){at_next();quit=1;}}break;
    }
#else
    switch(at_step){
    case 0: if(at_wait(SCR_HOME,10000)){at_next();open_channel(NULL,"samulx");}break;
    case 1: if(at_wait(SCR_CHAN,9000)){at_next();start_watch();}break;
    case 2: if(at_wait(SCR_WATCH,35000)){b=WPAD_BUTTON_PLUS;at_next();}break;
    case 3: if(at_wait(SCR_WATCH,3000)){b=WPAD_BUTTON_PLUS;at_next();}break;
    case 4: if(at_wait(SCR_WATCH,35000)){LOG("autotest end (chat reconectado)");at_next();quit=1;}break;
    }
#endif
    return b;
}
#endif

/* ---------------------------------------------------------------- principal */
static int last_px = -1, last_py = -1, last_pv = 0, last_screen = -1;
static u64 last_full = 0;

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    kickwii_mem2_init();
    gfx_init();
    input_init();
    fat_ok = fatInitDefault();
    tp_init();
    curl_global_init(CURL_GLOBAL_DEFAULT);
    i18n_init();               /* default: Wii system language; English for any other console language */
    k_lang_default_from_ui();  /* stream-language filter default follows it until the user picks one */
    if (fat_ok) cfg_load();    /* a language saved on SD/USB overrides the console language */
    t_start = gettime();
    dlog_init(fat_ok);
    guard_init();   /* vigilante del hilo principal (HOME de emergencia, log, corta sockets) */
    dlog("KickWii " TV_VERSION " | IOS %d | pantalla %s | SD %s", IOS_GetVersion(), gfx_widescreen() ? "16:9" : "4:3", fat_ok ? "ok" : "no");
    {
        extern unsigned char __bss_end[];
        u32 a1 = (u32)SYS_GetArena1Hi() - (u32)SYS_GetArena1Lo();
        u32 a2 = (u32)SYS_GetArena2Hi() - (u32)SYS_GetArena2Lo();
        dlog("MEM1 __bss_end %p arena1 %lu KB | MEM2 TX %08lx-%08lx (%lu KB) canvas %p arena2 %lu KB",
             (void *)__bss_end, (unsigned long)(a1/1024),
             (unsigned long)kickwii_mem2_bss_start(), (unsigned long)kickwii_mem2_bss_end(),
             (unsigned long)(kickwii_mem2_bss_size()/1024),
             (void *)canvas, (unsigned long)(a2/1024));
    }
#ifdef AUTOTEST
    mkdir("sd:/kickwii-test", 0777);
    atlog = fopen("sd:/kickwii-test/autotest.log", "w");
    LOG("autotest start server=%s", k_server);
#endif
    auth_init();
    thumbs_init();
    ui_set_backdrop(draw_home);
    rebuild_filter();
    int net = intro_run();          /* intro con la imagen de carga + Clair de lune; la red se inicia en paralelo */
#ifdef KBD_BENCH
    { char kbq[40] = ""; ui_set_backdrop(draw_home); sui_text_input(T("Buscar"), T("Escrib\xc3\xad el nombre de un canal"), kbq, sizeof(kbq) - 1); quit = 1; }
#endif
    if (!net) ui_toast(T("La red no est\xc3\xa1 lista; toc\xc3\xa1 Actualizar para reintentar."));
    else {
        check_server();
        if(auth_due())auth_ensure();
        load_live(1);
    }
#ifdef POLL_DEMO
    { char oc[48]; if (net && sh_cfg_read("abrir-canal.txt", oc, sizeof(oc)) && oc[0]) open_channel(NULL, oc); }   /* solo capturas de prueba */
#endif
    while (SYS_MainLoop() && !quit) {
        guard_where("loop: log");
        dlog_flush(0);
        /* la revision periodica de la sesion (cada ~58 min o al vencer el token) ya no corre
           mientras se mira un directo: cortaba el chat y hacia un pedido HTTP bloqueante en el hilo
           principal (si se trababa, imagen congelada + audio + botones muertos). Se hace al salir del
           directo; enviar un mensaje con el token vencido lo renueva igual (401 -> renovar). */
        if(screen!=SCR_WATCH&&auth_due()){guard_where("loop: auth_ensure");chat_stop();thumbs_pause(1);auth_ensure();thumbs_pause(0);}
        guard_where("loop: botones");

        u32 d = in_poll();
        int k;
        while ((k = in_key()) != 0) {
            if (k == 13) d |= WPAD_BUTTON_A;
            else if (k == 27) d |= WPAD_BUTTON_B;
            else if (k == 's' || k == '/') d |= WPAD_BUTTON_1;
        }
        if (d & WPAD_BUTTON_HOME) break;
        intro_music_tick();
        int plus_go = in_plus_edge(d);
        int minus_go = in_minus_edge(d);
        ui_begin(d);
        h_act = HA_NONE; s_act = 0; c_act = 0; b_act=0;rec_pick=-1;sb_pick = NULL; cl_act = 0; vod_act = 0;

        if (screen == SCR_WATCH) {
#ifdef AUTOTEST
            at_stats();
#endif
            ui_set_backdrop(NULL);
            thumbs_pause(1);

            int osd_vis = ticks_to_millisecs(gettime() - osd_t) < 5000 || tp_state() != TP_PLAYING;
            if (watching_media()) {
                if (plus_go) {
                    ui_toast(watching_vod ? T("Los VODs no tienen chat.") : T("Los clips no tienen chat."));
                    osd_t = gettime();   /* PLUS se saca de d: si no se toca osd_t, el toast queda detras del video */
                }
                /* no cancelar el flanco aca: plus_go ya se consumio arriba; cancelar
                   cada cuadro vacia la ventana de 90 ms y el toast nunca aparece */
                if (watch_details) watch_details = 0;   /* clip/VOD nunca muestra la columna de chat/encuesta */
                d &= ~(WPAD_BUTTON_PLUS | WPAD_BUTTON_MINUS | WPAD_BUTTON_1 | WPAD_BUTTON_2);
                minus_go = 0;   /* el follow usa minus_go, no d; si no, - abre Seguir en un VOD */
            }
#ifdef POLL_DEMO
            { static int lastdet=-1; if (d || watch_details!=lastdet) { dlog("DBG d=%08x plus_go=%d media=%d det=%d clip=%d vis=%d", (unsigned)d, plus_go, watching_media(), watch_details, watching_clip, osd_vis); dlog_flush(1); } lastdet=watch_details; }
#endif
            /* La encuesta/QR solo si la columna del chat llevaba visible >=500 ms. */
            if (layout_grace && ticks_to_millisecs(gettime() - layout_grace) < 500)
                d &= ~WPAD_BUTTON_A;
            if (watch_details && !watching_media() &&
                (!layout_grace || ticks_to_millisecs(gettime() - layout_grace) >= 500) &&
                poll_handle(&d, pinfo.slug)) {
                thumbs_pause(1);
                fs_details_was = fs_osd_was = -1;
                fs_last_pic = NULL; osd_t = gettime(); curpic = NULL;
                continue;
            }
            /* Solo un + fresco (flanco, debounce, no junto con A) cambia la vista.
               En pantalla completa A solo alterna el OSD; la votacion/QR corre
               unicamente cuando la columna del chat (con la encuesta) se dibuja. */
            if (!watching_media() && plus_go) { watch_details = !watch_details;
                layout_grace = gettime();
                /* + changes presentation, never tears down a running worker. */
                if (watch_details && !watch_chat_started) {
                    watch_chat_started = 1; chat_start(&pinfo);
                }}
            chat_set_visible(watch_details && !watching_media());   /* v1.3: avisos/encuestas en pausa con el chat oculto */
            guard_where("watch: tp_picture");
            curpic = tp_picture();
            guard_where("watch: dibujo");
            int wrote = watch_frame(d != 0);
            guard_where("watch: acciones");
            if(watching_media()){watch_social_pressed=0;chat_write_pressed=0;}
            if (vod_act == 1 && !watching_media()) { start_vod(vod_arg); continue; }
            if(watch_social_pressed||(minus_go||(d&WPAD_BUTTON_2))){int sub=watch_social_pressed?watch_social_pressed==2:!!(d&WPAD_BUTTON_2);watch_social_pressed=0;chat_stop();social_screen(pinfo.slug,sub);if(watch_chat_started)chat_start(&pinfo);thumbs_pause(1);fs_details_was=fs_osd_was=-1;fs_last_pic=NULL;osd_t=gettime();curpic=NULL;continue;}
            
            if(chat_write_pressed||(d&WPAD_BUTTON_1)){chat_write_pressed=0;if(!auth_ready()){chat_stop();auth_screen();if(watch_chat_started)chat_start(&pinfo);}if(auth_ready()&&!watch_chat_started){watch_chat_started=1;chat_start(&pinfo);}if(auth_ready())auth_compose(pinfo.slug,pinfo.broadcaster_user_id);thumbs_pause(1);fs_details_was=fs_osd_was=-1;fs_last_pic=NULL;osd_t=gettime();curpic=NULL;continue;}

            if (!wrote) { guard_where("watch: vsync"); VIDEO_WaitVSync(); }
            if (d & WPAD_BUTTON_B) { guard_where("watch: B -> stop_watch"); stop_watch(); screen = watching_clip ? SCR_CLIPS : SCR_CHAN; watching_clip = 0; watching_vod = 0; }
            if (d & WPAD_BUTTON_LEFT) { tp_set_volume(tp_volume() - 24); osd_t = gettime(); }
            if (d & WPAD_BUTTON_RIGHT) { tp_set_volume(tp_volume() + 24); osd_t = gettime(); }
            /* vis se calcula arriba, antes de tocar osd_t: si no, A nunca vuelve a mostrar el OSD */
            if (d & WPAD_BUTTON_A) osd_t = osd_vis ? 0 : gettime();
            else if (d) osd_t = gettime();
            continue;
        }

        /* pantallas con interfaz: redibujar solo si hace falta */
        u64 now = gettime();
        int moved = abs(in_ptr.x - last_px) + abs(in_ptr.y - last_py) >= 2 || in_ptr.valid != last_pv;
        int ms = ticks_to_millisecs(now - last_full);
        int dirty = d || moved || scroll != scroll_t || screen != last_screen || ms >= 250;
        if (!dirty) { VIDEO_WaitVSync(); continue; }
        thumbs_frame();
        if (screen == SCR_HOME) { ui_set_backdrop(draw_home); draw_home(); }
        else if (screen == SCR_SEARCH) { ui_set_backdrop(draw_search); draw_search(); }
        else if(screen==SCR_BROWSE){ui_set_backdrop(draw_browse);draw_browse();}
        else if(screen==SCR_CLIPS){ui_set_backdrop(draw_clips);draw_clips();}
        else if(screen==SCR_VODS){ui_set_backdrop(draw_vods);draw_vods();}
        else { ui_set_backdrop(draw_channel); draw_channel(); }
        ui_present();
        last_full = now; last_px = in_ptr.x; last_py = in_ptr.y; last_pv = in_ptr.valid; last_screen = screen;
        if (UI.consumed) d &= ~WPAD_BUTTON_A;

        /* acciones comunes: barra superior / lateral */
        int tb = 0;
        if (h_act >= 100) tb = h_act - 100;
        if (s_act >= 100) tb = s_act - 100;
        if (c_act >= 100) tb = c_act - 100;
        if(b_act>=100)tb=b_act-100;
        if(cl_act>=100)tb=cl_act-100;
        if(vod_act>=100)tb=vod_act-100;
        if(tb==TB_BROWSE || (plus_go&&screen!=SCR_CLIPS&&screen!=SCR_VODS)){browse_enter();continue;}
        if(rec_pick>=0){kstream_t r=live.v[rec_pick];open_channel(&r,r.slug);continue;}
        if (tb == TB_HOME) { screen = SCR_HOME; if(active_category.id){memset(&active_category,0,sizeof(active_category));load_live(1);} continue; }
        if (tb == TB_SEARCH || ((d & WPAD_BUTTON_1)&&screen!=SCR_BROWSE)) { do_search(); continue; }
        if (tb == TB_SETTINGS) { settings(); continue; }
        if (tb == TB_ACCOUNT) { chat_stop(); if (auth_has_session()) account_screen(); else { auth_screen(); if (auth_ready()) account_screen(); } thumbs_pause(0); continue; }
        if (sb_pick) { char sl[48]; snprintf(sl, sizeof(sl), "%s", sb_pick); int i; const kstream_t *f = NULL;
            for (i = 0; i < live.n; i++) if (!strcmp(live.v[i].slug, sl)) f = &live.v[i];
            open_channel(f, sl); continue; }

        if (screen == SCR_HOME) {
            int ncards = nflt + (live_more ? 1 : 0);
            switch (h_act) {
            case HA_OPEN: { const kstream_t *card = filtered_stream(h_arg); sel = h_arg; if (card) open_channel(card, card->slug); continue; }
            case HA_MORE: load_live(0); continue;
            case HA_LANG: next_language(); load_live(1); continue;
            case HA_REFRESH: load_live(1); continue;
            case HA_CAT: cat_sel = h_arg; sel = 0; scroll_t = 0; rebuild_filter(); continue;
            }
            if (ncards) {
                int os = sel;
                if (d & WPAD_BUTTON_LEFT)  sel = sel > 0 ? sel - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) sel = sel < ncards - 1 ? sel + 1 : sel;
                if (d & WPAD_BUTTON_UP)    sel = sel >= COLS ? sel - COLS : sel;
                if (d & WPAD_BUTTON_DOWN)  sel = sel + COLS < ncards ? sel + COLS : ncards - 1;
                if (os != sel || (d & (WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT | WPAD_BUTTON_UP | WPAD_BUTTON_DOWN))) { ensure_visible(); if (in_ptr.virt) in_ptr.valid = 0; }
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid) {
                    if (sel < nflt) { const kstream_t *card = filtered_stream(sel); if (card) open_channel(card, card->slug); continue; }
                    load_live(0); continue;
                }
            }
            if (d & WPAD_BUTTON_2) load_live(1);
            if (minus_go) { next_language(); load_live(1); }
            if (d & WPAD_BUTTON_B) settings();
        } else if(screen==SCR_BROWSE) {
            browse_move(d);
            if(b_act==1 || ((d&WPAD_BUTTON_A)&&!in_ptr.valid&&browse_n)){browse_open();continue;}
            if(b_act==2 || (d&WPAD_BUTTON_1)){browse_search();continue;}
            if(b_act==3 || minus_go){browse_groups_dialog();continue;}
            if(b_act==4 || (d&WPAD_BUTTON_2)){kc_stop();browse_gen=-1;bsel=browse_top=0;browse_enter();continue;}
            if(d&WPAD_BUTTON_B)screen=SCR_HOME;
        } else if (screen == SCR_SEARCH) {
            int extra = valid_slug(search_q) ? 1 : 0, n = results.n + extra;
            if (d & WPAD_BUTTON_UP) { if (rsel > 0) rsel--; if (in_ptr.virt) in_ptr.valid = 0; }
            if (d & WPAD_BUTTON_DOWN) { if (rsel < n - 1) rsel++; if (in_ptr.virt) in_ptr.valid = 0; }
            if (!s_act && (d & WPAD_BUTTON_A) && !in_ptr.valid && n) { s_act = 1; s_arg = rsel; }
            if (s_act == 1) {
                if (extra && s_arg == 0) open_channel(NULL, search_q);
                else { kstream_t r = results.v[s_arg - extra]; open_channel(&r, r.slug); }
                continue;
            }
            if (d & WPAD_BUTTON_B) screen = SCR_HOME;
        } else if (screen == SCR_CLIPS) {
            int per = clip_per_page(), cols = clip_cols();
            if (clips.n) {
                int os = clip_sel;
                if (d & WPAD_BUTTON_LEFT)  clip_sel = clip_sel > 0 ? clip_sel - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) clip_sel = clip_sel < clips.n - 1 ? clip_sel + 1 : clip_sel;
                if (d & WPAD_BUTTON_UP)    clip_sel = clip_sel >= cols ? clip_sel - cols : clip_sel;
                if (d & WPAD_BUTTON_DOWN)  clip_sel = clip_sel + cols < clips.n ? clip_sel + cols : clips.n - 1;
                if (plus_go || cl_act == 4) {
                    if ((clip_sel / per + 1) * per >= clips.n && clips.more) more_clips();
                    if ((clip_sel / per + 1) * per < clips.n) clip_sel = (clip_sel / per + 1) * per;
                }
                if (minus_go || cl_act == 3) clip_sel = clip_sel >= per ? (clip_sel / per - 1) * per : 0;
                if (os != clip_sel && in_ptr.virt) in_ptr.valid = 0;
                if (cl_act == 1) { start_clip(cl_arg); continue; }
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid && !UI.consumed) { start_clip(clip_sel); continue; }
            }
            if (cl_act == 2 || (d & WPAD_BUTTON_2)) { clip_period = (clip_period + 1) % 4; load_clips(1); continue; }
            if (cl_act == 5 || (d & WPAD_BUTTON_B)) { screen = SCR_CHAN; continue; }
        } else if (screen == SCR_VODS) {
            int per = clip_per_page(), cols = clip_cols();
            if (vods.n) {
                int os = vod_sel;
                if (d & WPAD_BUTTON_LEFT)  vod_sel = vod_sel > 0 ? vod_sel - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) vod_sel = vod_sel < vods.n - 1 ? vod_sel + 1 : vod_sel;
                if (d & WPAD_BUTTON_UP)    vod_sel = vod_sel >= cols ? vod_sel - cols : vod_sel;
                if (d & WPAD_BUTTON_DOWN)  vod_sel = vod_sel + cols < vods.n ? vod_sel + cols : vods.n - 1;
                if (plus_go || vod_act == 4) {
                    if ((vod_sel / per + 1) * per < vods.n) vod_sel = (vod_sel / per + 1) * per;
                }
                if (minus_go || vod_act == 3) vod_sel = vod_sel >= per ? (vod_sel / per - 1) * per : 0;
                if (os != vod_sel && in_ptr.virt) in_ptr.valid = 0;
                if (vod_act == 1) { start_vod(vod_arg); continue; }
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid && !UI.consumed) { start_vod(vod_sel); continue; }
            }
            if (vod_act == 5 || (d & WPAD_BUTTON_B)) { screen = SCR_CHAN; continue; }
        } else if (screen == SCR_CHAN) {
            int nv = vods.n < 4 ? vods.n : 4, minb = chan.live > 0 ? 0 : 1;
            if ((d & (WPAD_BUTTON_UP | WPAD_BUTTON_DOWN | WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT)) && in_ptr.virt) in_ptr.valid = 0;
            /* botones 0..4, Clips (CF_CLIPS), videos 6.. */
            if (d & WPAD_BUTTON_UP) {
                if (chan_focus == CF_CLIPS) chan_focus = 4;
                else if (chan_focus >= 6) chan_focus = CF_CLIPS;
                else chan_focus = chan_focus > minb ? chan_focus - 1 : minb;
            } else if (d & WPAD_BUTTON_DOWN) {
                if (chan_focus == 4) chan_focus = CF_CLIPS;
                else if (chan_focus < 4) chan_focus++;
                else if (chan_focus == CF_CLIPS) { if (nv) chan_focus = 6; }
            }
            if ((d & WPAD_BUTTON_LEFT) && chan_focus >= 6 && chan_focus != CF_CLIPS)
                chan_focus = chan_focus > 6 ? chan_focus - 1 : CF_CLIPS;
            else if ((d & WPAD_BUTTON_LEFT) && chan_focus <= 4)
                chan_focus = chan_focus > minb ? chan_focus - 1 : minb;
            if ((d & WPAD_BUTTON_RIGHT) && nv && chan_focus != CF_CLIPS)
                chan_focus = chan_focus < 6 ? (chan_focus < 4 ? chan_focus + 1 : 6) : (chan_focus < 5 + nv ? chan_focus + 1 : chan_focus);
            else if ((d & WPAD_BUTTON_RIGHT) && nv && chan_focus == CF_CLIPS) chan_focus = 6;
            else if ((d & WPAD_BUTTON_RIGHT) && chan_focus < 4) chan_focus++;
            if (!c_act && (d & WPAD_BUTTON_A) && !in_ptr.valid) {
                static const int actions[] = {1, 2, 3, 6, 7};
                if (chan_focus == CF_CLIPS) c_act = 8;
                else if (chan_focus <= 4) c_act = actions[chan_focus];
                else { c_act = 5; c_arg = chan_focus - 6; }
            }
            if (c_act == 8 || minus_go) { load_clips(0); continue; }
            if (c_act == 5) { start_vod(c_arg); continue; }
            if (vod_act == 1) { start_vod(vod_arg); continue; }
            if(c_act==6||c_act==7){chat_stop();social_screen(chan.slug,c_act==7);thumbs_pause(0);continue;}
            if (c_act == 1 && chan.live > 0) { start_watch(); continue; }
            if (c_act == 2) { if (k_server[0]) { k_play_mode = (k_play_mode + 1) % PM_N; cfg_save(); } else ui_toast(T("Configur\xc3\xa1 un servidor companion para elegir el modo.")); }
            if (c_act == 3 || (d & WPAD_BUTTON_B)) { screen = prev_screen == SCR_SEARCH ? SCR_SEARCH : (prev_screen==SCR_BROWSE?SCR_BROWSE:SCR_HOME); continue; }
            if (d & WPAD_BUTTON_2) { kstream_t c = chan; open_channel(&c, c.slug); }
        }
    }
    /* HOME / Salir: primero se muestra "Saliendo...", despues se cortan los pedidos de red, se frenan los
     * hilos de miniaturas y la pantalla se deja en negro (nada a medio dibujar mientras el cargador toma la RAM). */
    gfx_clear(C_BG);
    wordmark(SCR_W / 2 - 50, 200);
    gfx_text_c(&font_bold, SCR_W / 2, 250, T("Saliendo..."), C_DIM);
    gfx_present();
    guard_kill_socks(LWP_THREAD_NULL);
    kc_stop();chat_stop();tp_stop();
    thumbs_pause(1);
    dlog("salida");dlog_flush(1);
    if (atlog) fclose(atlog);
    gfx_black_now();
    return 0;
}
