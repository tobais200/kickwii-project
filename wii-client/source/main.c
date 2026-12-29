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
#include "hwcompat.h"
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
#include "wii_home.h"
#include "updater.h"
#include <ogc/wiilaunch.h>   /* v1.8.5: WII_Initialize / WII_LaunchTitle para volver al Homebrew Channel desde el canal WAD */
#include <ogc/es.h>
#include "wii_fx.h"
#include "guard.h"
#include "dlog.h"
#include "mem2.h"
#include "tvlink.h"
#include "social.h"
#include "points.h"
static int chat_write_pressed,watch_social_pressed,pts_force;
static int pts_bx,pts_by,pts_bw,pts_bh;   /* v1.8: boton "Reclamar recompensa" (ultimo cuadro dibujado; 0 = no se ve) */
static int info_card_r;                    /* v1.8: borde derecho de la tarjeta del canal (pantalla completa) */
static int pts_btn_hit(int x,int y){return pts_bw>0&&x>=pts_bx&&x<pts_bx+pts_bw&&y>=pts_by&&y<pts_by+pts_bh;}
#include "catalog.h"

/* ---------------------------------------------------------------- layout (640/854x480) */
#define TOP_H    52
#define SB_W     0
#define MX       16
#define MW       (SCR_W - 32)
#define HDR_Y    (TOP_H + 8)
#define CHIP_Y   (TOP_H + 36)
#define GRID_Y   (TOP_H + 66)
#define GRID_H   (SCR_H - 26 - GRID_Y)
#define CW       ((MW-(COLS-1)*CGAP_X)/COLS)
#define TH       (CW*9/16)
#define CH       (TH + 56)
#define CGAP_X   16
#define CGAP_Y   14
#define COLS     (gfx_widescreen()?4:3)

enum { SCR_HOME = 0, SCR_SEARCH, SCR_CHAN, SCR_WATCH, SCR_BROWSE, SCR_CLIPS, SCR_VODS, SCR_LIVE, SCR_FOLLOW };
static int screen = SCR_HOME, prev_screen = SCR_HOME;
static int fat_ok = 0, nand_ok = 0;
#define quit ui_quit   /* v1.6: una sola bandera de salida para main y para todas las capas (HOME en cualquier capa = salir) */

static klist_t live;                 /* feed en vivo */
static char live_after[160] = "";
static int live_more = 0, live_loaded = 0;
static char live_err[220] = "";
static int *flt = NULL, nflt = 0, nhidden = 0;
static char cats[8][48],catsart[8][768]; static unsigned long catsid[8]; static int ncats = 0, cat_sel = 0;
/* interfaz nueva: Inicio con tiras de directos por categoria (las 4 principales). Se piden de a una, solo cuando la fila
   entra en pantalla; las miniaturas se cargan al dibujar cada tarjeta visible (cache LRU de thumbs.c). */
#define NSTRIP 4
#define STRIP_N 12
static klist_t hstrip[NSTRIP]; static int hstrip_state[NSTRIP], hstrip_sel[NSTRIP]; static char hstrip_name[NSTRIP][48];
static unsigned long hstrip_id[NSTRIP]; static u64 hstrip_next[NSTRIP]; static int strip_want = -1;
static void strips_reset(void) { int k; for (k = 0; k < NSTRIP; k++) { klist_clear(&hstrip[k]); hstrip_state[k] = 0; hstrip_sel[k] = 0; hstrip_name[k][0] = 0; hstrip_id[k] = 0; hstrip_next[k] = 0; } strip_want = -1; }
/* Inicio: UNA tira "Eventos" debajo de Categorias, solo con eventos especiales (ver kw_events). Se pide cuando
 * su lugar entra en pantalla; sin eventos especiales (o si falla) la tira no existe: ni titulo ni fila vacia. */
#define NEV 1
enum { EVK_NONE = 0, EVK_LIVE, EVK_FEAT };
static klist_t ev_live, ev_feat;   /* un directo/canal concreto por tarjeta */
static int ev_state = 0, ev_n = 0, ev_kind[NEV], ev_sel[NEV], ev_want = 0;   /* ev_state: 0 sin pedir, 1 listo, -1 error */
static volatile int evt_run = 0, evt_done = 1, evt_cancel = 0, evt_discard = 0;   /* refresco de Eventos en segundo plano (mas abajo) */
static void events_reset(void) { if (evt_run) { evt_cancel = 1; evt_discard = 1; } klist_clear(&ev_live); klist_clear(&ev_feat); ev_state = 0; ev_n = 0; ev_sel[0] = 0; ev_want = 0; }
static int ev_items(int j) { if (ev_state <= 0 || j >= ev_n) return 0; return ev_kind[j] == EVK_LIVE ? ev_live.n : ev_kind[j] == EVK_FEAT ? ev_feat.n : 0; }
static int bsel=0,b_act=0,rec_pick=-1,watch_details=1;
static u64 layout_grace = 0;
static int watch_chat_started = 0;
static int browse_ids[KC_CAP],browse_n,browse_top,browse_gen=-1,browse_mature=-1;
static unsigned long browse_group;
static char browse_query[64];
static kc_category active_category;
#define BCOLS (gfx_widescreen()?6:4)
#define BCW ((MW-(BCOLS-1)*12)/BCOLS)
#define BCH ((BCW*5/4)>160?160:(BCW*5/4))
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
    if(ui_hover(MX,SCR_H-40,MW,14))dr=1;              /* borde de abajo (pie de la grilla) */
    else if(ui_hover(MX,70,MW,8))dr=-1;              /* borde de arriba (entre el estado y la grilla) */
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
        if (j == ncats) {snprintf(cats[ncats],sizeof(cats[0]),"%s",live.v[i].cat);snprintf(catsart[ncats],sizeof(catsart[0]),"%s",live.v[i].catart);catsid[ncats]=live.v[i].catid;ncats++;}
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
static const char *net_notice = NULL;   /* aviso fijo de "sin red": queda hasta que la red aparece; Actualizar lo oculta mientras reintenta */
static void net_notice_update(void) {
    if (!net_notice) return;
    if (sh_net_up()) { net_notice = NULL; ui_notice(NULL); dlog("red: lista, se quita el aviso fijo"); }
    else ui_notice(net_notice);
}
/* r7: con el aviso fijo de "sin red" activo, los errores de red al cargar listas no salen como toast
 * (el toast tapaba el aviso ~4 s; el error ya queda escrito en la pantalla) */
static void net_err_toast(const char *err) {
    if (net_notice && !sh_net_up()) { dlog("red: aviso fijo activo, sin toast: %s", err); return; }
    ui_toast(err);
}
static void load_live(int reset) {
    if (net_notice) ui_notice(NULL);
    sh_net_retry();   /* Actualizar: reintenta la red aunque haya fallado hace poco */
    ui_backdrop_suspend(1);
    char err[220] = "";
    int more = 0;
    sui_busy("KickWii", reset ? T("Cargando canales en vivo...") : T("Cargando m\xc3\xa1s canales..."));
    if (reset) {
        thumbs_flush();
        /* busy_draw()/curl progress can re-enter draw_home(): never leave stale
           filter indices pointing into a cleared or partially rebuilt list. */
        free(flt); flt = NULL; nflt = nhidden = ncats = 0;
        strips_reset(); events_reset();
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
    if (r < 0) net_err_toast(err);
    LOG("live: r=%d n=%d more=%d mock=%d err=%s", r, live.n, live_more, k_last_mock, err);
    rebuild_filter();
    sui_busy_end();
    ui_backdrop_suspend(0);
    net_notice_update();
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
    if (r < 0 && !from) { net_err_toast(err); return; }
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
#define RECON_MAX 4
static int recon_tries = 0, recon_active = 0;
static u64 recon_next_t = 0;
static void recon_reset(void) { recon_tries = 0; recon_active = 0; recon_next_t = 0; }

static void start_watch(void) {
    recon_reset();
    kc_pause(1);
    warm_watch_images();
    chat_arm_replay(0, NULL, 0);   /* directo: chat en vivo, no repeticion */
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
    points_set_channel(pinfo.slug);   /* v1.8: puntos del canal y recompensas diarias (solo con Cuenta TV; hilo propio, primer pedido a los ~4 s) */
    social_recent_add(pinfo.slug, pinfo.name);
    playing = 1;
    screen = SCR_WATCH;
    osd_t = gettime();
    LOG("play: channel=%s direct=%d",pinfo.slug,!k_server[0]);
    dlog("ver canal %s (%s)", pinfo.slug, k_server[0] ? "servidor LAN" : "directo");
}

static void stop_watch(void) { recon_reset(); points_stop(); chat_stop();tp_stop(); playing = 0; thumbs_pause(0); kc_pause(0); }

/* ---------------------------------------------------------------- clips del canal (v1.2, solo lectura) */
static kcliplist_t clips;
static int clip_period = 2, clip_sel = 0, clips_loaded = 0, cl_act = 0, cl_arg = 0;
static int watching_media(void) { return watching_clip || watching_vod; }
/* v1.6: la columna de chat existe en directos y en VODs (repeticion del chat original); los clips no tienen */
static int chat_col_ok(void) { return !watching_media() || watching_vod; }
static double media_pts0 = -1;      /* primer pts de un clip/VOD (barra de progreso) */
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
    if (r < 0) net_err_toast(err);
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
    chat_stop(); points_stop();
    thumbs_pause(1);
    tp_play_clip(pl, c->duration);
    free(pl);
    chat_arm_replay(0, NULL, 0);
    recon_reset();
    social_recent_add(pinfo.slug, pinfo.name);
    watching_clip = 1; watch_details = 0; watch_chat_started = 0; media_pts0 = -1;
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
    if (!v->playable) { ui_toast(v->subonly ? T("Este VOD es solo para suscriptores. Vinculá tu cuenta de Kick en Cuenta para verlo.") : T("Este VOD no se puede reproducir.")); return; }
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
    chat_stop(); points_stop();
    thumbs_pause(1);
    if (playing) tp_stop();
    tp_play_vod(url, v->duration);
    free(url);
    watching_vod = 1; watching_clip = 0; media_pts0 = -1;
    chat_arm_replay(vods.cid ? vods.cid : pinfo.channel_id, v->start, v->duration);   /* v1.6: chat original del VOD, sincronizado con la posicion */
#ifdef POLL_DEMO
    { char nc[8]; if (sh_cfg_read("vod-sin-chat.txt", nc, sizeof(nc)) && nc[0]) chat_arm_replay(vods.cid ? vods.cid : pinfo.channel_id, "2020-01-01 00:00:00", v->duration); }   /* prueba: VOD sin chat guardado */
#endif
    recon_reset();
    social_recent_add(pinfo.slug, pinfo.name);
    watch_details = k_chat_on; watch_chat_started = watch_details;
    if (watch_chat_started) chat_start(&pinfo);
    playing = 1;
    screen = SCR_WATCH;
    osd_t = gettime();
    LOG("play vod %s (%d s)", v->id, v->duration);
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

/* ================================================================ interfaz nueva
 * Interfaz estilo app de Kick para TV: barra flotante arriba (buscar, Inicio, Categorias,
 * En vivo, Seguidos), destacado a pantalla completa con imagen fija que se funde a negro,
 * filas de tarjetas anchas con borde verde al elegir y barra de ayuda abajo.
 * Los botones hacen exactamente lo mismo que en la v1.3; solo cambia el dibujo. */
enum { TB_NONE = 0, TB_HOME, TB_SEARCH, TB_SETTINGS, TB_BROWSE, TB_ACCOUNT, TB_LIVE, TB_FOLLOW, TB_RECENTS };
enum { NV_SEARCH = 0, NV_HOME, NV_CATS, NV_LIVE, NV_FOLLOW, NV_N };
static int nav_focus = -1;
static const int nav_tb[NV_N] = { TB_SEARCH, TB_HOME, TB_BROWSE, TB_LIVE, TB_FOLLOW };
static int nav_tab(void) {
    switch (screen) {
    case SCR_HOME: return NV_HOME;
    case SCR_BROWSE: return NV_CATS;
    case SCR_LIVE: return NV_LIVE;
    case SCR_FOLLOW: return NV_FOLLOW;
    case SCR_SEARCH: return NV_SEARCH;
    }
    return -1;
}
static void home_logo(int x, int y) { text_bold(&font_title, x, y, "KickWii", C_ACCENT); }
static int tb_hot = 0;   /* el puntero estaba sobre un boton de la barra superior (ultimo dibujo) */
static int topbar(void) {
    int act = TB_NONE, i, tot = 0, w[NV_N];
    const char *lab[NV_N] = { NULL, T("Inicio"), T("Categor\xc3\xad" "as"), T("En vivo"), T("Seguidos") };
    home_logo(16, 12);
    if (ui_click(8, 6, 110, 36)) act = TB_HOME;
    w[0] = 38;
    for (i = 1; i < NV_N; i++) w[i] = gfx_text_w(&font_bold, lab[i]) + (gfx_widescreen() ? 28 : 18);
    for (i = 0; i < NV_N; i++) tot += w[i];
    int px = (SCR_W - tot - 8) / 2, py = 10, ph = 32;
    if (px < 116) px = 116;
    gfx_rrect(px, py, tot + 8, ph, 16, 0x000000, 195);
    wii_fx_gloss(px, py, tot + 8, ph, 16, 28);
    gfx_rframe(px, py, tot + 8, ph, 16, 1, 0x363A42, 255);
    int x = px + 4, tab = nav_tab();
    for (i = 0; i < NV_N; i++) {
        int hov = ui_hover(x, py + 2, w[i], ph - 4), foc = nav_focus == i;
        int te = wii_fx_ease(wii_fx_rect_id(x, py, w[i], ph), hov || foc);
        if (foc) { gfx_rrect(x, py + 3, w[i], ph - 6, 13, 0xFFFFFF, 255); wii_fx_gloss(x, py + 3, w[i], ph - 6, 13, 46); }
        else if (te > 0) { gfx_rrect(x, py + 3, w[i], ph - 6, 13, 0x2F3238, (te * 235) / 255); wii_fx_gloss(x, py + 3, w[i], ph - 6, 13, (te * 26) / 255); }
        else if (i == tab) { gfx_rrect(x, py + 3, w[i], ph - 6, 13, 0x1A2616, 210); wii_fx_gloss(x, py + 3, w[i], ph - 6, 13, 24); }
        u32 c = foc ? C_DARK : (i == tab ? C_ACCENT : C_TEXT);
        if (i == 0) gfx_icon(IC_SEARCH, x + w[i] / 2, py + ph / 2, 15, c);
        else gfx_text_c(&font_bold, x + w[i] / 2, py + (ph - font_bold.line_h) / 2 + 1, lab[i], c);
        if (ui_click(x, py + 2, w[i], ph - 4)) act = nav_tb[i];
        x += w[i];
    }
    /* derecha: ajustes (menu) y cuenta (avatar) */
    int ax = SCR_W - 44, ay = 10;
    {
        int hov = ui_hover(ax, ay, 32, 32);
        const kimg_t *ai = auth_ready() && auth_avatar()[0] ? thumb_get(auth_avatar()) : NULL;
        if (hov) gfx_circle(ax + 16, ay + 16, 18, C_ACCENT, 255);
        if (ai) gfx_blit_scaled_round(ai->px, ai->w, ai->h, ax, ay, 32, 32, 16);
        else { gfx_circle(ax + 16, ay + 16, 16, auth_ready() ? C_ACCENT : C_PANEL2, 255); gfx_icon(IC_USER, ax + 16, ay + 16, 16, auth_ready() ? C_DARK : C_DIM); }
        u32 dc = !k_server[0] ? C_WARN : (k_server_ok ? (k_last_mock ? C_WARN : C_ACCENT) : C_LIVE);   /* Directo / LAN / DEMO */
        gfx_circle(ax + 28, ay + 28, 5, 0x000000, 255); gfx_circle(ax + 28, ay + 28, 3, dc, 255);
        if (ui_click(ax, ay, 32, 32)) act = TB_ACCOUNT;
    }
    {
        int mx = ax - 38, hov = ui_hover(mx, ay, 32, 32);
        gfx_circle(mx + 16, ay + 16, 15, hov ? 0x2F3238 : 0x000000, hov ? 255 : 160);
        gfx_icon(IC_MENU, mx + 16, ay + 16, 14, hov ? C_TEXT : C_DIM);
        if (ui_click(mx, ay, 32, 32)) act = TB_SETTINGS;
    }
    int rx_btn = ax - 76;
    if (rx_btn > px + tot + 12) {
        int hov = ui_hover(rx_btn, ay, 32, 32);
        u32 rc = hov ? C_ACCENT : C_DIM;
        gfx_circle(rx_btn + 16, ay + 16, 15, hov ? 0x2F3238 : 0x000000, hov ? 255 : 160);
        gfx_ring(rx_btn + 16, ay + 16, 8, 2, rc, 255);
        gfx_rect(rx_btn + 15, ay + 11, 2, 6, rc);
        gfx_rect(rx_btn + 15, ay + 16, 5, 2, rc);
        if (ui_click(rx_btn, ay, 32, 32)) act = TB_RECENTS;
    }
    tb_hot = ui_hover(8, 6, 110, 36) || ui_hover(px, py, tot + 8, ph) || ui_hover(ax - 76, ay, 108, 32);
    return act;
}

/* numeros cortos estilo TV: 6.9K, 12K, 1.2M */
static void fmt_k(int n, char *o, int sz) {
    if (n >= 1000000) snprintf(o, sz, "%d.%dM", n / 1000000, (n / 100000) % 10);
    else if (n >= 10000) snprintf(o, sz, "%dK", n / 1000);
    else if (n >= 1000) snprintf(o, sz, "%d.%dK", n / 1000, (n / 100) % 10);
    else snprintf(o, sz, "%d", n);
}
static int live_badge(int x, int y) {
    const char *t = T("EN VIVO"); int w = gfx_text_w(&font_small, t) + 14;
    gfx_rrect(x, y, w, 18, 4, 0x000000, 210);
    gfx_rframe(x, y, w, 18, 4, 1, C_ACCENT, 255);
    text_bold(&font_small, x + 7, y + 1, t, C_ACCENT);
    return w;
}
static int view_badge(int x, int y, int n) {
    char v[24]; fmt_k(n, v, sizeof(v));
    int w = gfx_text_w(&font_small, v) + 24;
    gfx_rrect(x, y, w, 18, 4, 0x000000, 210);
    gfx_circle(x + 9, y + 9, 3, C_ACCENT, 255);
    gfx_text(&font_small, x + 16, y + 1, v, C_TEXT);
    return w;
}
/* imagen recortada para cubrir w x h (sin deformar), con esquinas redondeadas */
static void blit_cover(const kimg_t *im, int x, int y, int w, int h, int r) {
    if (!im || !im->px || w <= 0 || h <= 0) return;
    int sw = im->w, sh = im->h, sx = 0, sy = 0;
    if ((long long)im->w * h > (long long)im->h * w) { sw = im->h * w / h; sx = (im->w - sw) / 2; }
    else { sh = im->w * h / w; sy = (im->h - sh) / 4; }
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    int cx0, cy0, cx1, cy1; gfx_get_clip(&cx0, &cy0, &cx1, &cy1);
    for (int j = 0; j < h; j++) {
        int yy = y + j; if (yy < cy0 || yy >= cy1) continue;
        const u32 *row = im->px + (sy + j * sh / h) * im->w + sx;
        for (int i = 0; i < w; i++) {
            int xx = x + i; if (xx < cx0 || xx >= cx1) continue;
            int dx = i < r ? r - i : (i >= w - r ? i - (w - r - 1) : 0);
            int dy = j < r ? r - j : (j >= h - r ? j - (h - r - 1) : 0);
            if (dx && dy && dx * dx + dy * dy > r * r + r) continue;
            canvas[yy * SCR_W + xx] = row[i * sw / w];
        }
    }
}
/* miniatura mas grande para el destacado (la API publica 160p/360p/480p/720p en el srcset) */
static void hd_thumb(const char *thumb, char *out, int sz) {
    const char *q = strstr(thumb, "thumbnail.jpeg?height=");
    if (!q) { snprintf(out, sz, "%s", thumb); return; }
    snprintf(out, sz, "%.*sthumbnail.jpeg?height=360", (int)(q - thumb), thumb);
}

/* ---- destacado: imagen fija a pantalla completa, fundida a negro a la izquierda y abajo.
 * Se escala con filtro bilineal una sola vez por imagen a un bufer en MEM2; despues cada
 * cuadro solo copia filas (el puntero no vuelve a escalar nada). */
static u32 *hero_buf = NULL;
static const u32 *hero_key = NULL;
static int hero_kw = 0, hero_kh = 0, hero_kW = 0, hero_kH = 0, hero_failed = 0;
static inline u32 mixc(u32 a, u32 b, unsigned w) {
    if (!w || a == b) return a;
    unsigned iw = 256 - w;
    u32 rb = ((a & 0xff00ff) * iw + (b & 0xff00ff) * w) >> 8;
    u32 g = ((a & 0xff00) * iw + (b & 0xff00) * w) >> 8;
    return (rb & 0xff00ff) | (g & 0xff00);
}
static void hero_render(u32 *dst, const kimg_t *im, int W, int H) {
    static short x0s[SCR_MAX_W]; static unsigned char xws[SCR_MAX_W]; static short mx[SCR_MAX_W];
    int iw = im->w, ih = im->h, x, y;
    /* cubrir W x H: escala = max(W/iw, H/ih); recorte centrado en X, arriba en Y */
    long long scx = ((long long)W << 16) / iw, scy = ((long long)H << 16) / ih, sc = scx > scy ? scx : scy;
    int dw = (int)((iw * sc) >> 16), dh = (int)((ih * sc) >> 16), ox = (dw - W) / 2;
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int fadeL = W * 62 / 100;
    for (x = 0; x < W; x++) {
        long f = (long)(((long long)(x + ox) * iw * 256) / dw) - 128;
        if (f < 0) f = 0;
        int sx = f >> 8, w = f & 255;
        if (sx >= iw - 1) { sx = iw - 1; w = 0; }
        x0s[x] = sx; xws[x] = w;
        if (x < fadeL) { int t = (fadeL - x) * 256 / fadeL; mx[x] = 256 - (226 * t * t >> 16); } else mx[x] = 256;
    }
    int b0 = H * 46 / 100;
    for (y = 0; y < H; y++) {
        long f = (long)(((long long)y * ih * 256) / dh) - 128;
        if (f < 0) f = 0;
        int sy = f >> 8, wy = f & 255;
        if (sy >= ih - 1) { sy = ih - 1; wy = 0; }
        const u32 *r0 = im->px + sy * iw, *r1 = im->px + (sy + 1 < ih ? sy + 1 : sy) * iw;
        int my = 256;
        if (y < 72) my = my * (256 - (150 * (72 - y) / 72)) >> 8;
        if (y > b0) { int t = (y - b0) * 256 / (H - b0); if (t > 256) t = 256; int s = t * t * (768 - 2 * t) >> 16; my = my * (256 - s) >> 8; }
        u32 *d = dst + y * W;
        for (x = 0; x < W; x++) {
            int sx = x0s[x], sx1 = sx + 1 < iw ? sx + 1 : sx;
            u32 top = mixc(r0[sx], r0[sx1], xws[x]), bot = mixc(r1[sx], r1[sx1], xws[x]);
            u32 p = mixc(top, bot, wy);
            int m = mx[x] * my >> 8;
            if (m >= 256) { d[x] = p; continue; }
            d[x] = ((((p & 0xff00ff) * m) >> 8) & 0xff00ff) | ((((p & 0xff00) * m) >> 8) & 0xff00);
        }
    }
}
static void draw_hero(const kimg_t *im, int H) {
    int W = SCR_W;
    if (H > SCR_H) H = SCR_H;
    if (!im || !im->px || im->w < 2 || im->h < 2) return;
    if (!hero_buf && !hero_failed) { hero_buf = kickwii_mem2_alloc(SCR_MAX_W * SCR_H * 4, 32); if (!hero_buf) hero_failed = 1; }
    if (!hero_buf) return;   /* sin MEM2: fondo negro (igual se ve la fila) */
    if (hero_key != im->px || hero_kw != im->w || hero_kh != im->h || hero_kW != W || hero_kH != H) {
        hero_render(hero_buf, im, W, H);
        hero_key = im->px; hero_kw = im->w; hero_kh = im->h; hero_kW = W; hero_kH = H;
    }
    int cx0, cy0, cx1, cy1; gfx_get_clip(&cx0, &cy0, &cx1, &cy1);
    for (int y = cy0; y < H && y < cy1; y++) memcpy(canvas + y * W + cx0, hero_buf + y * W + cx0, (cx1 - cx0) * 4);
}
static void hero_forget(void) { hero_key = NULL; }

/* tarjeta ancha de directo (fila de Inicio / Seguidos / Buscar) */
static int wide_card(const kstream_t *s, int x, int y, int w, int h, int focus, int badges) {
    int hov = ui_hover(x, y, w, h);
    const kimg_t *im = s->thumb[0] ? thumb_get(s->thumb) : NULL;
    if (!im && s->live > 0 && s->channel_id) {   /* resultados de busqueda / favoritos sin miniatura: la del directo, en baja */
        char u[128]; snprintf(u, sizeof u, "https://web.kick.com/api/v1/channels/%lu/thumbnail.jpeg?height=160", s->channel_id);
        im = thumb_get(u);
    }
    if (!im && s->banner[0]) im = thumb_get(s->banner);
    if (im) blit_cover(im, x, y, w, h, 8);
    else {
        gfx_rrect(x, y, w, h, 8, gfx_mix(s->color, C_BG, 160), 255);
        int d = h * 55 / 100; avatar(s, s->avatar, x + (w - d) / 2, y + (h - d) / 2, d, 0);
    }
    if (badges) {
        if (h >= 100) { char v[24]; live_badge(x + 8, y + 8); fmt_k(s->viewers, v, sizeof v); view_badge(x + w - 8 - (gfx_text_w(&font_small, v) + 24), y + 8, s->viewers); }
        else view_badge(x + 6, y + h - 24, s->viewers);
    }
    if (s->mature) { gfx_rrect(x + w - 34, y + h - 24, 28, 17, 4, C_LIVE, 255); gfx_text(&font_small, x + w - 29, y + h - 23, "+18", 0xFFFFFF); }
    if (focus || hov) gfx_rframe(x - 3, y - 3, w + 6, h + 6, 10, 3, C_ACCENT, 255);
    return hov;
}
/* tarjeta de categoria: portada recortada + nombre en mayusculas abajo */
static void upcase(const char *in, char *out, int sz) {
    int i; for (i = 0; in[i] && i < sz - 1; i++) out[i] = (in[i] >= 'a' && in[i] <= 'z') ? in[i] - 32 : in[i];
    out[i] = 0;
}
static int cat_card(const char *name, const char *art, int x, int y, int w, int h, int focus, int active) {
    int hov = ui_hover(x, y, w, h);
    const kimg_t *im = art && art[0] ? thumb_get(art) : NULL;
    if (im) blit_cover(im, x, y, w, h, 8);
    else { gfx_rrect(x, y, w, h, 8, 0x1E2A18, 255); gfx_vgrad(x + 4, y + h / 3, w - 8, h * 2 / 3 - 4, 0x1E2A18, 0x0B1208); }
    gfx_vgrad_a(x, y + h - h * 2 / 5, w, h * 2 / 5, 0x000000, 0, 200);
    char up[96]; upcase(name, up, sizeof up);
    const Font *f = gfx_text_w(&font_title, up) <= w - 12 ? &font_title : &font_bold;
    int tw = gfx_text_w(f, up);
    if (tw > w - 12) gfx_text_fit(f, x + 6, y + h - f->line_h - 4, up, C_TEXT, w - 12);
    else { gfx_text(f, x + (w - tw) / 2, y + h - f->line_h - 4, up, C_TEXT); gfx_text(f, x + (w - tw) / 2 + 1, y + h - f->line_h - 4, up, C_TEXT); }
    if (active) gfx_circle(x + w - 12, y + 12, 5, C_ACCENT, 255);
    if (focus || hov) gfx_rframe(x - 3, y - 3, w + 6, h + 6, 10, 3, C_ACCENT, 255);
    return hov;
}
static void row_title(int x, int y, const char *green, const char *rest) {
    text_bold(&font_bold, x, y, green, C_ACCENT);
    if (rest && rest[0]) text_bold(&font_bold, x + gfx_text_w(&font_bold, green) + 1, y, rest, C_TEXT);
}
/* titulo en dos colores desde una sola traduccion "verde|resto": cada idioma elige el orden (Live| channels, ...) */
static void row_title_pair(int x, int y, const char *pair) {
    char g[96]; const char *bar = strchr(pair, '|');
    if (!bar) { row_title(x, y, pair, NULL); return; }
    int n = bar - pair; if (n > (int)sizeof(g) - 1) n = sizeof(g) - 1;
    memcpy(g, pair, n); g[n] = 0;
    row_title(x, y, g, bar + 1);
}
static void demo_notice(void) {
    if (k_last_mock && k_server_ok) {
        gfx_rrect(MX + 20, SCR_H - 58, MW - 40, 24, 6, C_WARN, 240);
        gfx_text_fit(&font_small, MX + 30, SCR_H - 54, k_notice[0] ? k_notice : T("DATOS DEMO (kick.com no respondi\xc3\xb3)"), C_DARK, MW - 60);
    }
}
/* desplazamiento suave hacia un objetivo */
static int ease(int *v, int t) { int o = *v; *v += (t - *v) / 3; if (abs(t - *v) < 3) *v = t; return o != *v; }

enum { HA_NONE = 0, HA_OPEN, HA_MORE, HA_LANG, HA_REFRESH, HA_CAT, HA_SETTINGS, HA_STRIP, HA_STRIPALL, HA_EVENT, HA_RECENT };
static int h_act = HA_NONE, h_arg = 0;

/* ---------------------------------------------------------------- Inicio: destacado + filas */
static int home_srow = 0;   /* fila a la que sigue el scroll (el puntero mueve el foco, no el scroll) */
#define HROW_REC   2
#define HROW_EV0   3
#define HROW_ST0   (3 + NEV)
#define HROW_TOT   (3 + NEV + NSTRIP)
static int home_row = 0, hcat = 0, hrec = 0, hsc[HROW_TOT], hsc_t[HROW_TOT], hv = 0, hv_t = 0;   /* filas: 0 directos, 1 categorias, 2 recientes, 3 eventos, 4.. tiras */
static int home_anim = 0;   /* 1 mientras algo se desliza: redibujar */
/* interfaz nueva: puntero en el borde de una fila -> desplazarla (Inicio categorias, Seguidos); flechita si hay mas */
static void row_edge(int *t, int y, int h, int content, int view) {
    int max = content - view; if (max < 0) max = 0;
    if (*t > max) *t = max;
    if (max > 0 && *t < max) { gfx_rrect(SCR_W - 30, y + h / 2 - 15, 24, 30, 6, C_PANEL2, 235); gfx_icon(IC_PLAY, SCR_W - 17, y + h / 2, 12, C_ACCENT); }
    if (*t > 0) { gfx_rrect(6, y + h / 2 - 15, 24, 30, 6, C_PANEL2, 235); gfx_icon(IC_BACK, 18, y + h / 2, 12, C_ACCENT); }
    if (!in_ptr.valid) return;
    if (ui_hover(SCR_W - 28, y, 28, h) && *t < max) { *t += 10; if (*t > max) *t = max; home_anim = 1; }
    if (ui_hover(0, y, 26, h) && *t > 0) { *t -= 10; if (*t < 0) *t = 0; home_anim = 1; }
}
#define HROW_CW (gfx_widescreen() ? 150 : 136)
#define HROW_CH (HROW_CW * 9 / 16)
#define HCAT_CW (gfx_widescreen() ? 100 : 92)
#define HCAT_CH (HCAT_CW * 4 / 3)
#define HROW_GAP 12
#define HROW0_Y 324
#define HROW1_Y (HROW0_Y + HROW_CH + 56)
#define HEV_CW (gfx_widescreen() ? 404 : 384)
#define HEV_UW (gfx_widescreen() ? 470 : 440)   /* tarjeta de proximo: mas ancha para el poster casi cuadrado (~9:10) */
#define HEV_IH (HEV_CW * 10 / 21)          /* alto de la imagen de la tarjeta en vivo (~2,1:1) */
#define HEV_INFO 62                        /* texto debajo de la imagen en vivo / margen para la etiqueta de fechas */
#define HEV_CH (HEV_IH + HEV_INFO)
#define HREC_CW (gfx_widescreen() ? 156 : 142)
#define HREC_CH 52
#define HREC_Y  (HROW1_Y + HCAT_CH + 52)
static int home_nrec(void) { return active_category.id ? 0 : social_recents(NULL, NULL, 15); }
#define HEV_Y(j) ((home_nrec() > 0 ? (HREC_Y + HREC_CH + 46) : (HROW1_Y + HCAT_CH + 56)) + (j) * (HEV_CH + 30))
#define HSTRIP_Y(k) (HEV_Y(home_nev()) + (k) * 140)
/* filas validas del Inicio */
static int home_nev(void) { if (active_category.id || ev_state <= 0) return 0; return ev_n; }   /* sin pedir o sin especiales: no hay fila */
static int home_nstrips(void) { return active_category.id ? 0 : (ncats < NSTRIP ? ncats : NSTRIP); }
static int home_row_ok(int r) { if (r == 0) return 1; if (r == 1) return !active_category.id && ncats > 0; if (r == HROW_REC) return home_nrec() > 0; if (r < HROW_ST0) return r >= HROW_EV0 && r - HROW_EV0 < home_nev(); return r - HROW_ST0 < home_nstrips(); }
static int home_row_step(int r, int dir) { int n = r + dir; while (n >= 0 && n < HROW_TOT && !home_row_ok(n)) n += dir; return n >= 0 && n < HROW_TOT ? n : r; }
/* abajo de cada fila (sin escalar) para que quede entera a la vista al enfocarla */
static int home_row_bottom(int r) { if (r == 0) return HROW0_Y + HROW_CH + 22; if (r == 1) return HROW1_Y + HCAT_CH + 4; if (r == HROW_REC) return HREC_Y + HREC_CH + 10; if (r < HROW_ST0) return HEV_Y(r - HROW_EV0) + HEV_CH + 22; return HSTRIP_Y(r - HROW_ST0) + HROW_CH + 22; }
/* "En 3 d" / "En 5 h" hasta el inicio de un evento (con el reloj de la Wii ya sincronizado por HTTPS); si no, la fecha */
static void fmt_until(const char *start, char *o, int sz) {
    int Y, M, D, h, m, s;
    o[0] = 0;
    if (!start[0] || sscanf(start, "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &m, &s) != 6) return;
    if (!sh_clock_synced()) { snprintf(o, sz, "%02d/%02d", D, M); return; }
    long t0 = days_from_civil(Y, M, D) * 86400L + h * 3600 + m * 60 + s;
    long mins = (t0 - (long)sh_clock_now()) / 60;
    if (mins < 1) mins = 1;
    if (mins < 60) snprintf(o, sz, T("En %d min"), (int)mins);
    else {   /* al mas cercano (10 d 23 h -> "En 11 d"); si redondea a 48 h pasa a dias */
        long hrs = (mins + 30) / 60, days = (mins + 720) / 1440;
        if (mins < 48 * 60 && hrs < 48) snprintf(o, sz, T("En %d h"), (int)hrs);
        else snprintf(o, sz, T("En %d d"), (int)(days < 2 ? 2 : days));
    }
}
/* ---------------------------------------------------------------- tarjeta de evento (v1.5, como kick.com/events)
 * EN VIVO ("En vivo ahora mismo"): imagen ancha ~2,1:1 con esquinas redondeadas y borde fino, pastilla oscura
 *   arriba a la izquierda (punto verde + espectadores, "109,5 mil"); debajo, fuera de la imagen: el nombre del
 *   evento en negrita y mayusculas | linea vertical | avatar + nombre del streamer (+N) "Canales participantes";
 *   debajo, pastillas grises con la categoria y el idioma.
 * PROXIMO ("Proximos eventos"): tarjeta ancha con fondo oscuro tenido con el color del arte, poster 3:4 a la
 *   izquierda con la etiqueta blanca de fechas ("18-19 dic") en su esquina superior izquierda; a la derecha el
 *   titulo en negrita, 2-3 lineas de descripcion, avatar + organizador (con tilde si esta verificado), pastillas
 *   y la campanita "Recuerdamelo" abajo a la derecha (decorativa). */

static const char *ev_month(int m) {
    static const char *const es[] = { "ene", "feb", "mar", "abr", "may", "jun", "jul", "ago", "sep", "oct", "nov", "dic" };
    static const char *const en[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    static const char *const pt[] = { "jan", "fev", "mar", "abr", "mai", "jun", "jul", "ago", "set", "out", "nov", "dez" };
    if (m < 1 || m > 12) return "";
    return ui_lang == LANG_ES ? es[m - 1] : ui_lang == LANG_PT ? pt[m - 1] : en[m - 1];
}
/* etiqueta de fechas del proximo evento: "18 dic" o "18-19 dic" (fin en hora de Argentina, UTC-3) */
static void ev_dates(const char *start, const char *end, char *o, int sz) {
    int Y, M, D, h, m, s, Y2, M2, D2, h2, m2, s2;
    o[0] = 0;
    if (sscanf(start, "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &m, &s) != 6) return;
    long d0 = days_from_civil(Y, M, D) + (h * 3600 + m * 60 + s - 3 * 3600) / 86400;
    if (h < 3) d0 = days_from_civil(Y, M, D) - 1;
    long d1 = d0;
    if (sscanf(end, "%d-%d-%d%*c%d:%d:%d", &Y2, &M2, &D2, &h2, &m2, &s2) == 6) {
        d1 = days_from_civil(Y2, M2, D2);
        if (h2 < 3) d1--;
        if (d1 < d0) d1 = d0;
    }
    /* dia y mes de d0 / d1: se parte del dia del mes de inicio y se avanza (los eventos duran pocos dias) */
    int dd0 = D + (int)(d0 - days_from_civil(Y, M, D)), mm0 = M;
    static const int md[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    while (dd0 > md[mm0 - 1] + (mm0 == 2 && Y % 4 == 0)) { dd0 -= md[mm0 - 1]; mm0 = mm0 % 12 + 1; }
    while (dd0 < 1) { mm0 = (mm0 + 10) % 12 + 1; dd0 += md[mm0 - 1]; }
    int dd1 = dd0 + (int)(d1 - d0), mm1 = mm0;
    while (dd1 > md[mm1 - 1] + (mm1 == 2 && Y % 4 == 0)) { dd1 -= md[mm1 - 1]; mm1 = mm1 % 12 + 1; }
    if (d1 == d0) snprintf(o, sz, "%d %s", dd0, ev_month(mm0));
    else if (mm1 == mm0) snprintf(o, sz, "%d-%d %s", dd0, dd1, ev_month(mm0));
    else snprintf(o, sz, "%d %s-%d %s", dd0, ev_month(mm0), dd1, ev_month(mm1));
}
static const char *ev_lang_label(const char *code, const kstream_t *s) {
    if (code && code[0]) for (int i = 0; i < 11; i++) if (!strcmp(k_langs[i], code) && i != 1) return k_lang_name(i);
    return s->lang;
}
static const char *ev_cat_label(const kstream_t *s) {
    if (!strcasecmp(s->cat, "Special Events")) return T("Eventos especiales");
    return s->cat;
}
/* pastilla gris redondeada; devuelve el ancho */
static int ev_chip(int x, int y, const char *t) {
    if (!t || !t[0]) return 0;
    int w = gfx_text_w(&font_small, t) + 16;
    gfx_rrect(x, y, w, 20, 10, 0xFFFFFF, 38);
    gfx_text(&font_small, x + 8, y + 2, t, 0xE6E8EE);
    return w;
}
/* texto en varias lineas (hasta maxl), la ultima con "..." si no entra */
static void ev_lines(const Font *f, int x, int y, int w, const char *s, int maxl, u32 c) {
    char buf[220]; int lh = f->line_h + 1;
    for (int l = 0; l < maxl && *s; l++) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (l == maxl - 1) { gfx_text_fit(f, x, y + l * lh, s, c, w); break; }
        /* mayor prefijo (cortando en espacios) que entra */
        int best = 0, n = strlen(s);
        for (int k = 1; k <= n; k++) {
            if (k < n && s[k] != ' ') continue;
            int len = k; while (len > 0 && s[len - 1] == ' ') len--;
            snprintf(buf, sizeof buf, "%.*s", len, s);
            if (gfx_text_w(f, buf) <= w) best = k; else break;
        }
        if (!best) { gfx_text_fit(f, x, y + l * lh, s, c, w); break; }
        int len = best; while (len > 0 && s[len - 1] == ' ') len--;
        snprintf(buf, sizeof buf, "%.*s", len, s);
        gfx_text(f, x, y + l * lh, buf, c);
        s += best;
    }
}
static void ev_calendar_icon(int x, int y, u32 c) {   /* 12x12 */
    gfx_rrect(x, y + 2, 12, 10, 2, c, 255);
    gfx_rect(x + 2, y + 6, 8, 5, 0xFFFFFF);
    gfx_rect(x + 3, y, 2, 4, c); gfx_rect(x + 7, y, 2, 4, c);
}
static void ev_bell_icon(int cx, int cy, u32 c) {
    gfx_circle(cx, cy - 2, 5, c, 255);
    gfx_rect(cx - 5, cy - 2, 10, 5, c);
    gfx_rect(cx - 7, cy + 3, 14, 2, c);
    gfx_circle(cx, cy + 6, 2, c, 255);
}
/* degradado horizontal de izquierda a derecha dentro de un rectangulo redondeado */
static void ev_hgrad_round(int x, int y, int w, int h, int r, u32 c0, u32 c1) {
    for (int i = 0; i < w; i++) {
        u32 c = gfx_mix(c0, c1, i * 255 / (w > 1 ? w - 1 : 1));
        int dx = i < r ? r - i : (i >= w - r ? i - (w - r - 1) : 0);
        int in = 0;
        if (dx) { int k = r * r - dx * dx; while ((in + 1) * (in + 1) <= k) in++; in = r - in; }
        if (h - 2 * in > 0) gfx_rect(x + i, y + in, 1, h - 2 * in, c);
    }
}
static int event_card(const kstream_t *s, int idx, int x, int y, int w, int h, int focus) {
    int hov = ui_hover(x, y, w, h);
    const kevx_t *X = idx >= 0 && idx < KEV_OUT ? &kw_evx[idx] : NULL;
    const char *evname = s->bio[0] ? s->bio : s->title;
    int ih = HEV_IH;
    if (s->live) {
        /* ---- imagen ---- */
        const kimg_t *art = s->banner[0] ? thumb_get(s->banner) : NULL;
        if (art && (!art->px || art->w <= 0 || art->h <= 0)) art = NULL;
        const kimg_t *th = !art && s->thumb[0] ? thumb_get(s->thumb) : NULL;
        gfx_rrect(x, y, w, ih, 8, C_PANEL, 255);
        if (art) blit_cover(art, x, y, w, ih, 8);
        else if (th) blit_cover(th, x, y, w, ih, 8);
        else { gfx_rrect(x, y, w, ih, 8, gfx_mix(s->color, C_BG, 150), 255); avatar(s, s->avatar, x + w / 2 - 24, y + ih / 2 - 24, 48, 0); }
        gfx_rframe(x, y, w, ih, 8, 1, 0xFFFFFF, 50);
        /* pastilla de espectadores */
        { char v[24]; fmt_count(s->viewers, v, sizeof v);
          int pw = gfx_text_w(&font_small, v) + 26;
          gfx_rrect(x + 10, y + 10, pw, 20, 10, 0x000000, 150);
          gfx_circle(x + 20, y + 20, 3, C_ACCENT, 255);
          gfx_text(&font_small, x + 27, y + 12, v, C_TEXT); }
        /* ---- debajo de la imagen ---- */
        int ty = y + ih + 10, tx = x + 2;
        char up[120]; upcase(evname, up, sizeof up);
        int ew = gfx_text_w(&font_bold, up) + 1, maxew = w * 42 / 100;
        if (ew > maxew) ew = maxew;
        gfx_text_fit(&font_bold, tx, ty, up, C_TEXT, ew);
        int dx = tx + ew + 12;
        gfx_rect_a(dx, ty - 4, 1, 44, 0xFFFFFF, 60);
        int ax = dx + 14, ad = 30;
        /* avatares superpuestos: el del streamer principal y hasta 2 de otros participantes */
        const char *avs[3] = { s->avatar, X ? X->av2 : "", X ? X->av3 : "" };
        int nav = 1 + (avs[1][0] != 0) + (avs[2][0] != 0 && avs[1][0]), step = ad * 3 / 4;
        for (int k = nav - 1; k >= 0; k--) {   /* de derecha a izquierda: el principal queda encima */
            int cx0 = ax + k * step;
            if (k) {   /* otros participantes: aro oscuro; si su imagen todavia no llego, un circulo gris (no el del principal) */
                gfx_circle(cx0 + ad / 2, ty - 6 + ad / 2, ad / 2 + 2, 0x4A4D55, 255);   /* aro gris: se distingue aunque el avatar sea oscuro */
                const kimg_t *ai = thumb_get(avs[k]);
                if (ai && ai->px) gfx_blit_scaled_round(ai->px, ai->w, ai->h, cx0, ty - 6, ad, ad, ad / 2);
                else gfx_circle(cx0 + ad / 2, ty - 6 + ad / 2, ad / 2, 0x3A3D44, 255);
            } else avatar(s, avs[k], cx0, ty - 6, ad, 0);
        }
        int nx = ax + ad + (nav - 1) * step + 10, nch = X ? X->nch : 0;
        char nm[80];
        if (nch > 1) snprintf(nm, sizeof nm, "%s +%d", s->name, nch - 1); else snprintf(nm, sizeof nm, "%s", s->name);
        int avail = x + w - nx;
        text_bold(&font_small, nx, ty - 5, nm, C_TEXT);
        gfx_text_fit(&font_small, nx, ty + 13, nch > 0 ? T("Canales participantes") : (s->cat[0] ? s->cat : T("En vivo")), C_DIM, avail);   /* v1.6: directo suelto (sin evento): su categoria */
        if (gfx_text_w(&font_small, nm) > avail) gfx_text_fit(&font_small, nx, ty - 5, nm, C_TEXT, avail);
        int cy = ty + 34, cx = tx;
        cx += ev_chip(cx, cy, ev_cat_label(s)); if (cx != tx) cx += 6;
        ev_chip(cx, cy, ev_lang_label(X ? X->lang : "", s));
        if (focus || hov) gfx_rframe(x - 4, y - 4, w + 8, ih + HEV_INFO + 4, 11, 3, C_ACCENT, 255);
        return hov;
    }
    /* ---- proximo ---- */
    u32 tint = X && X->tint ? X->tint : 0x1D2340;
    u32 bg = gfx_mix(tint, 0x0B0C14, 90);
    gfx_rrect(x, y, w, h, 10, bg, 255);
    ev_hgrad_round(x, y, w, h, 10, gfx_mix(tint, 0xFFFFFF, 28), gfx_mix(tint, 0x05060A, 190));
    /* poster 3:4 a la izquierda */
    int ph = h - 16, pw = ph * 9 / 10, px = x + 12, py = y + 8;   /* poster casi cuadrado (~9:10, como kick.com/events) */
    if (pw > w * 46 / 100) pw = w * 46 / 100;
    const char *purl = X && X->poster[0] ? X->poster : s->banner;
    const kimg_t *po = purl[0] ? thumb_get(purl) : NULL;
    if (po && (!po->px || po->w <= 0 || po->h <= 0)) po = NULL;
    gfx_rrect(px, py, pw, ph, 6, 0x000000, 120);
    if (po) blit_cover(po, px, py, pw, ph, 6);
    else avatar(s, s->avatar, px + pw / 2 - 24, py + ph / 2 - 24, 48, 0);
    gfx_rframe(px, py, pw, ph, 6, 1, 0xFFFFFF, 40);
    /* etiqueta de fechas, montada sobre la esquina superior izquierda del poster */
    { char dt[40]; ev_dates(s->start, X ? X->end : "", dt, sizeof dt);
      if (dt[0]) {
          int tw = gfx_text_w(&font_small, dt) + 30, tx = px - 6, ty = py - 12;
          gfx_rrect(tx, ty, tw, 22, 4, 0xF4F4F6, 255);
          ev_calendar_icon(tx + 6, ty + 4, 0x55585F);
          text_bold(&font_small, tx + 23, ty + 3, dt, 0x1A1B1F);
      } }
    /* derecha */
    int rx = px + pw + 16, rw = x + w - 14 - rx;
    text_bold(&font_bold, rx, y + 16, evname, C_TEXT);
    if (gfx_text_w(&font_bold, evname) + 1 > rw) gfx_text_fit(&font_bold, rx, y + 16, evname, C_TEXT, rw);
    const char *desc = X && X->desc[0] ? X->desc : s->title;
    ev_lines(&font_small, rx, y + 40, rw, desc, 3, 0xD5D7DE);
    int ay = y + h - 84, ad = 28;
    avatar(s, s->avatar, rx, ay, ad, 0);
    int nx = rx + ad + 8;
    text_bold(&font_small, nx, ay + (ad - font_small.line_h) / 2, s->name, C_TEXT);
    int nw = gfx_text_w(&font_small, s->name);
    gfx_circle(nx + nw + 11, ay + ad / 2, 7, C_ACCENT, 255); gfx_icon(IC_OK, nx + nw + 11, ay + ad / 2, 9, 0x0B0C14);
    int cy = y + h - 48, cx = rx;
    cx += ev_chip(cx, cy, ev_cat_label(s)); if (cx != rx) cx += 6;
    ev_chip(cx, cy, ev_lang_label(X ? X->lang : "", s));
    { const char *rm = T("Recu\xc3\xa9rdamelo"); int tw = gfx_text_w(&font_small, rm);
      int bx = x + w - 14 - tw;
      gfx_text(&font_small, bx, y + h - 24, rm, 0xE6E8EE);
      ev_bell_icon(bx - 12, y + h - 17, 0xE6E8EE); }
    gfx_rframe(x, y, w, h, 10, 1, 0xFFFFFF, 30);
    if (focus || hov) gfx_rframe(x - 4, y - 4, w + 8, h + 8, 13, 3, C_ACCENT, 255);
    return hov;
}
/* id de una categoria: el del directo, o el del catalogo (por nombre) */
static unsigned long cat_id_by_name(const char *name) {
    int ids[64], n = kc_view(ids, 64, k_show_mature, 0, name), i;
    for (i = 0; i < n; i++) { kc_category c; if (kc_get(ids[i], &c) && !strcasecmp(c.name, name)) return c.id; }
    return 0;
}
static const char *home_lang_hint(char *b, int sz) { snprintf(b, sz, T("Idioma: %s"), k_lang_name(k_lang)); return b; }
static void draw_home(void) {
    int W = SCR_W, i;
    int ncards = nflt + (live_more ? 1 : 0);
    gfx_clear(0x000000);
    if (sel >= ncards) sel = ncards ? ncards - 1 : 0;
    if (sel < 0) sel = 0;
    const kstream_t *f = sel < nflt ? filtered_stream(sel) : (nflt ? filtered_stream(nflt - 1) : NULL);
    /* el fondo grande del destacado solo se dibuja (y se pide) con el foco en la fila principal; desde
     * Categorias para abajo queda el fondo oscuro y la imagen se libera al asentarse el scroll; al volver se recarga */
    if (!home_row_ok(home_srow)) home_srow = 0;
    int hero_vis = home_srow == 0;
    if (f && hero_vis) {
        char hd[768]; hd_thumb(f->thumb, hd, sizeof hd);
        const kimg_t *im = thumb_get(hd);
        if (!im) im = thumb_get(f->thumb);
        draw_hero(im, gfx_widescreen() ? SCR_H : 360);
    }
    if (!home_row_ok(home_row)) home_row = 0;
    hv_t = 0;
    if (!home_row_ok(home_srow)) home_srow = 0;
    if (home_srow) { hv_t = home_row_bottom(home_srow) + 6 - (SCR_H - 26); if (hv_t < 0) hv_t = 0; }
    /* v1.5: la fila elegida nunca deja su titulo bajo la barra de arriba (la de Eventos es mas alta que la pantalla libre) */
    if (home_srow == HROW_REC) { int tmax = HREC_Y - 30 - 50; if (hv_t > tmax) hv_t = tmax < 0 ? 0 : tmax; }
    else if (home_srow >= HROW_EV0 && home_srow < HROW_ST0) { int tmax = HEV_Y(home_srow - HROW_EV0) - 30 - 50; if (hv_t > tmax) hv_t = tmax < 0 ? 0 : tmax; }
    else if (home_srow >= HROW_ST0) { int tmax = HSTRIP_Y(home_srow - HROW_ST0) - 30 - 50; if (hv_t > tmax) hv_t = tmax < 0 ? 0 : tmax; }
    home_anim = ease(&hv, hv_t);
    int oy = -hv;
    if (f && 62 + oy > 44) { int lw = live_badge(16, 62 + oy); view_badge(16 + lw + 6, 62 + oy, f->viewers); }
    int iy = 206 + oy;
    if (f && iy > 44 && iy < SCR_H - 26 - 60) {
        avatar(f, f->avatar, 16, iy, 60, 1);
        text_bold(&font_title, 90, iy + 2, f->name, C_TEXT);
        char line[160];
        snprintf(line, sizeof line, "%s%s%s", f->cat, f->cat[0] && f->lang[0] ? " \xc2\xb7 " : "", f->lang);
        gfx_text_fit(&font_body, 90, iy + 30, line, C_DIM, W * 60 / 100);
        char up[200]; upcase(f->title[0] ? f->title : T("(sin t\xc3\xadtulo)"), up, sizeof up);
        gfx_text_fit(&font_small, 90, iy + 50, up, C_TEXT, W * 60 / 100);
    }
    /* puntos del carrusel */
    if (nflt > 1 && 296 + oy > 44 && 296 + oy < SCR_H - 26) {
        int nd = nflt < 7 ? nflt : 7, act = sel % nd, dx = W / 2 - (nd * 12 + 14) / 2, dy = 298 + oy;
        for (i = 0; i < nd; i++) {
            if (i == act) { gfx_rrect(dx, dy - 3, 24, 6, 3, C_ACCENT, 255); dx += 30; }
            else { gfx_circle(dx + 3, dy, 3, 0xFFFFFF, 170); dx += 12; }
        }
    }
    /* fila 0: directos */
    {
        int y = HROW0_Y + oy, cw = HROW_CW, ch = HROW_CH, view = W - MX;
        char rest[120];
        if (active_category.id) snprintf(rest, sizeof rest, " \xc2\xb7 %s", active_category.name);
        else if (cat_sel > 0 && cat_sel <= ncats) snprintf(rest, sizeof rest, " \xc2\xb7 %s", cats[cat_sel - 1]);
        else rest[0] = 0;   /* sin categoria: "En vivo ahora" entero, traducido */
        int pin = in_ptr.y >= 44 && in_ptr.y < SCR_H - 26;
        gfx_clip(0, 44, W, SCR_H - 26 - 44);
        if (rest[0]) row_title(MX, y - 24, T("En vivo"), rest); else row_title_pair(MX, y - 24, T("En vivo| ahora"));
        gfx_noclip();
        int fx = sel * (cw + HROW_GAP);
        if (fx < hsc_t[0]) hsc_t[0] = fx;
        if (fx + cw > hsc_t[0] + view - 16) hsc_t[0] = fx + cw - view + 16;
        if (hsc_t[0] < 0) hsc_t[0] = 0;
        home_anim |= ease(&hsc[0], hsc_t[0]);
        gfx_clip(0, 44, W, SCR_H - 26 - 44);
        /* fuera de la pantalla (scroll hacia abajo) no se dibuja ni se pide ninguna miniatura */
        for (i = 0; i < ncards && y + ch + 20 > 44 && y < SCR_H - 26; i++) {
            int x = MX + i * (cw + HROW_GAP) - hsc[0];
            if (x + cw < 0 || x > W) continue;
            int foc = home_row == 0 && i == sel && !in_ptr.valid && nav_focus < 0;
            if (i < nflt) {
                const kstream_t *s = filtered_stream(i); if (!s) continue;
                int hov = wide_card(s, x, y, cw, ch, foc, 1);
                gfx_text_fit(&font_small, x, y + ch + 4, s->name, foc || hov ? C_TEXT : C_DIM, cw);
                if (hov && pin && sel != i) { sel = i; home_row = 0; }
                if (pin && ui_click(x, y, cw, ch + 20)) { h_act = HA_OPEN; h_arg = i; }
            } else {
                int hov = ui_hover(x, y, cw, ch) && pin;
                gfx_rrect(x, y, cw, ch, 8, hov || foc ? C_PANEL2 : C_PANEL, 255);
                gfx_icon(IC_DOWN, x + cw / 2, y + ch / 2 - 12, 18, C_ACCENT);
                gfx_text_c(&font_small, x + cw / 2, y + ch / 2 + 4, T("Mostrar m\xc3\xa1s"), C_TEXT);
                if (foc || hov) gfx_rframe(x - 3, y - 3, cw + 6, ch + 6, 10, 3, C_ACCENT, 255);
                if (pin && ui_click(x, y, cw, ch)) h_act = HA_MORE;
            }
        }
        gfx_noclip();
        if (!nflt) {
            const char *a = live_loaded ? (live_err[0] ? T("No se pudo cargar la lista") : T("No hay directos para este filtro")) : T("Cargando...");
            gfx_text_c(&font_bold, W / 2, 180, a, C_DIM);
            if (live_err[0]) gfx_text_c(&font_small, W / 2, 204, live_err, C_FAINT);
            if (nhidden) gfx_text_c(&font_small, W / 2, 224, T("(hay canales ocultos por el filtro +18/apuestas)"), C_FAINT);
        }
    }
    /* fila 1: categorias (las de los directos cargados) */
    {
        int y = HROW1_Y + oy, cw = HCAT_CW, ch = HCAT_CH, n = active_category.id ? 0 : ncats + 1, view = W - MX;
        int pin = in_ptr.y >= 44 && in_ptr.y < SCR_H - 26;
        if (n > 1 && y < SCR_H - 26 && y + ch > 44) {
            gfx_clip(0, 44, W, SCR_H - 26 - 44);
            row_title_pair(MX, y - 24, T("Categor\xc3\xad" "as| para vos"));
            gfx_noclip();
            int fx = hcat * (cw + HROW_GAP);
            if (fx < hsc_t[1]) hsc_t[1] = fx;
            if (fx + cw > hsc_t[1] + view - 16) hsc_t[1] = fx + cw - view + 16;
            if (hsc_t[1] < 0) hsc_t[1] = 0;
            home_anim |= ease(&hsc[1], hsc_t[1]);
            gfx_clip(0, 44, W, SCR_H - 26 - 44);
            for (i = 0; i < n; i++) {
                int x = MX + i * (cw + HROW_GAP) - hsc[1];
                if (x + cw < 0 || x > W) continue;
                int foc = home_row == 1 && i == hcat && !in_ptr.valid && nav_focus < 0;
                int hov = cat_card(i ? cats[i - 1] : T("Todas"), i ? catsart[i - 1] : "", x, y, cw, ch, foc, cat_sel == i);
                if (hov && pin) { hcat = i; home_row = 1; }
                if (pin && ui_click(x, y, cw, ch)) { h_act = HA_CAT; h_arg = i; }
            }
            gfx_noclip();
            row_edge(&hsc_t[1], y, ch, n * (cw + HROW_GAP) + 16, view);
        }
    }
    /* fila 2: canales recientes (v1.8.6) */
    {
        char rslugs[15][48], rnames[15][64];
        int nr = active_category.id ? 0 : social_recents(rslugs, rnames, 15);
        int y = HREC_Y + oy, cw = HREC_CW, ch = HREC_CH, view = W - MX;
        int pin = in_ptr.y >= 44 && in_ptr.y < SCR_H - 26;
        if (nr > 0 && y < SCR_H - 26 && y + ch > 44) {
            if (hrec >= nr) hrec = nr - 1;
            gfx_clip(0, 44, W, SCR_H - 26 - 44);
            row_title(MX, y - 24, T("Recientes"), "");
            int fx = hrec * (cw + HROW_GAP);
            if (fx < hsc_t[HROW_REC]) hsc_t[HROW_REC] = fx;
            if (fx + cw > hsc_t[HROW_REC] + view - 16) hsc_t[HROW_REC] = fx + cw - view + 16;
            if (hsc_t[HROW_REC] < 0) hsc_t[HROW_REC] = 0;
            home_anim |= ease(&hsc[HROW_REC], hsc_t[HROW_REC]);
            for (i = 0; i < nr; i++) {
                int x = MX + i * (cw + HROW_GAP) - hsc[HROW_REC];
                if (x + cw < 0 || x > W) continue;
                int foc = home_row == HROW_REC && i == hrec && !in_ptr.valid && nav_focus < 0;
                int hov = ui_hover(x, y, cw, ch) && pin;
                const kstream_t *ls = NULL;
                for (int j = 0; j < live.n; j++) if (!strcasecmp(live.v[j].slug, rslugs[i])) { ls = &live.v[j]; break; }
                gfx_rrect(x, y, cw, ch, 8, hov || foc ? C_PANEL2 : C_PANEL, 255);
                if (ls) {
                    avatar(ls, ls->avatar, x + 8, y + 10, 32, 0);
                    gfx_circle(x + 36, y + 38, 4, C_ACCENT, 255);
                } else {
                    gfx_circle(x + 24, y + 26, 16, 0x2F3238, 255);
                    gfx_icon(IC_USER, x + 24, y + 26, 16, C_DIM);
                }
                /* v1.8.6: medir antes de dibujar; un nombre largo nunca pasa de x + cw - 4 */
                if (gfx_text_w(&font_small, rnames[i]) > cw - 54) gfx_text_fit(&font_small, x + 46, y + 9, rnames[i], foc || hov ? C_TEXT : C_DIM, cw - 54);
                else text_bold(&font_small, x + 46, y + 9, rnames[i], foc || hov ? C_TEXT : C_DIM);
                char sub[64];
                if (ls) { char vc[24]; fmt_count(ls->viewers, vc, sizeof(vc)); snprintf(sub, sizeof(sub), "%s · %s", T("EN VIVO"), vc); }
                else snprintf(sub, sizeof(sub), "@%s", rslugs[i]);
                gfx_text_fit(&font_small, x + 46, y + 27, sub, ls ? C_ACCENT : C_FAINT, cw - 54);
                if (foc || hov) gfx_rframe(x - 3, y - 3, cw + 6, ch + 6, 10, 3, C_ACCENT, 255);
                if (hov && pin) { hrec = i; home_row = HROW_REC; }
                if (pin && ui_click(x, y, cw, ch)) { h_act = HA_RECENT; h_arg = i; }
            }
            gfx_noclip();
            row_edge(&hsc_t[HROW_REC], y, ch, nr * (cw + HROW_GAP) + 16, view);
        }
    }
    /* tira de eventos especiales (debajo de Categorias/Recientes); se pide cuando su lugar entra en pantalla */
    /* (tambien en cuanto se baja a Categorias, para que la fila ya este cuando se sigue bajando) */
    if (ev_state == 0 && !ev_want && !active_category.id && (HEV_Y(0) + oy < SCR_H - 26 - 20 || home_row >= 1 || home_srow >= 1)) ev_want = 1;
    {
        int j, ne = home_nev(), ch = HEV_CH, view = W - MX, pin = in_ptr.y >= 44 && in_ptr.y < SCR_H - 26;
        for (j = 0; j < ne; j++) {
            int y = HEV_Y(j) + oy, r = HROW_EV0 + j, kind = ev_state > 0 ? ev_kind[j] : EVK_NONE;
            if (y > SCR_H - 26 || y + ch + 20 < 44) continue;
            int cw = kind == EVK_FEAT ? HROW_CW : HEV_CW, n = ev_items(j);
            /* ancho de cada tarjeta (en vivo HEV_CW, proximo HEV_UW) y su x acumulada */
#define EVW(k) (kind == EVK_FEAT ? HROW_CW : (ev_live.v[k].live ? HEV_CW : HEV_UW))
            int evx[KEV_OUT + 1]; evx[0] = 0;
            for (i = 0; i < n && i < KEV_OUT; i++) evx[i + 1] = evx[i] + EVW(i) + HROW_GAP;
            int eview = kind == EVK_FEAT ? view : view - 30;   /* margen para que la flecha no pise el borde de la tarjeta */
            gfx_clip(0, 44, W, SCR_H - 26 - 44);
            if (y - 24 >= 46) row_title_pair(MX, y - 24, T("Eventos"));
            if (ev_sel[j] >= n) ev_sel[j] = n ? n - 1 : 0;
            int fx = n && ev_sel[j] < KEV_OUT ? evx[ev_sel[j]] : 0, fw = n && ev_sel[j] < KEV_OUT ? EVW(ev_sel[j]) : cw;
            if (fx < hsc_t[r]) hsc_t[r] = fx;
            if (fx + fw > hsc_t[r] + eview - 16) hsc_t[r] = fx + fw - eview + 16;
            if (hsc_t[r] < 0) hsc_t[r] = 0;
            home_anim |= ease(&hsc[r], hsc_t[r]);
            if (!n) {
                for (i = 0; i < 3; i++) gfx_rrect(MX + i * (HEV_CW + HROW_GAP), y, HEV_CW, ch, 8, C_PANEL, 255);
                gfx_text_c(&font_small, W / 2, y + ch / 2 - 6, ev_state < 0 ? T("No se pudieron cargar los eventos") : T("Cargando..."), C_DIM);
            } else {
                for (i = 0; i < n && i < KEV_OUT; i++) {
                    int x = MX + evx[i] - hsc[r]; cw = EVW(i);
                    if (x + cw < 0 || x > W) continue;
                    int foc = home_row == r && i == ev_sel[j] && !in_ptr.valid && nav_focus < 0, hov;
                    if (kind == EVK_FEAT) {
                        const kstream_t *s = &ev_feat.v[i];
                        hov = wide_card(s, x, y, cw, ch, foc, 1);
                        gfx_text_fit(&font_small, x, y + ch + 4, s->name, foc || hov ? C_TEXT : C_DIM, cw);
                    } else {
                        const kstream_t *ev = &ev_live.v[i];
                        hov = event_card(ev, i, x, y, cw, ch, foc);
                    }
                    if (hov && pin) { ev_sel[j] = i; home_row = r; }
                    if (pin && ui_click(x, y, cw, ch + 20)) { h_act = HA_EVENT; h_arg = j * 100 + i; }
                }
            }
            if (n > 1 && kind != EVK_FEAT) {   /* puntitos de pagina: cual evento esta elegido */
                int dx = MX + HEV_CW - n * 14 + 4, dy = y + ch + 11;
                for (i = 0; i < n; i++) gfx_circle(dx + i * 14, dy, i == ev_sel[j] ? 4 : 3, i == ev_sel[j] ? C_ACCENT : C_FAINT, 255);
            }
            gfx_noclip();
            if (y - 24 < 46 && y + ch > 90) {   /* v1.5: titulo fijo bajo la barra mientras las tarjetas siguen a la vista (no queda tapado) */
                gfx_rect_a(0, 44, W, 24, C_BG, 220); row_title_pair(MX, 46, T("Eventos"));
            }
            if (kind == EVK_FEAT) row_edge(&hsc_t[r], y, ch, n * (cw + HROW_GAP) + 16, view);
            else row_edge(&hsc_t[r], y, ch, (n < KEV_OUT ? evx[n] : evx[KEV_OUT]) + 16 + 30, view);
#undef EVW
        }
    }
    /* tiras de directos de las categorias principales (se piden al entrar en pantalla) */
    {
        int k, ns = home_nstrips(), cw = HROW_CW, ch = HROW_CH, view = W - MX, pin = in_ptr.y >= 44 && in_ptr.y < SCR_H - 26;
        for (k = 0; k < ns; k++) {
            int y = HSTRIP_Y(k) + oy, r = HROW_ST0 + k;
            if (y > SCR_H - 26 || y + ch + 20 < 44) continue;
            if (strcmp(hstrip_name[k], cats[k])) { klist_clear(&hstrip[k]); hstrip_state[k] = 0; hstrip_sel[k] = 0; }
            if (hstrip_state[k] == 0 && strip_want < 0 && y < SCR_H - 26 - 20 && (!hstrip_next[k] || gettime() >= hstrip_next[k])) strip_want = k;
            const klist_t *L = &hstrip[k]; int n = hstrip_state[k] > 0 ? L->n : 0, items = n + 1;
            gfx_clip(0, 44, W, SCR_H - 26 - 44);
            {   /* titulo: nombre de la categoria (clic: abrirla) */
                int tw = gfx_text_w(&font_bold, cats[k]) + 1, hv2 = pin && ui_hover(MX, y - 26, tw + 90, 22);
                text_bold(&font_bold, MX, y - 24, cats[k], hv2 ? C_ACCENT : C_TEXT);
                gfx_text(&font_small, MX + tw + 10, y - 22, T("Ver todo >"), hv2 ? C_ACCENT : C_DIM);
                if (pin && ui_click(MX, y - 26, tw + 90, 22)) { h_act = HA_STRIPALL; h_arg = k; }
            }
            int fx = hstrip_sel[k] * (cw + HROW_GAP);
            if (fx < hsc_t[r]) hsc_t[r] = fx;
            if (fx + cw > hsc_t[r] + view - 16) hsc_t[r] = fx + cw - view + 16;
            if (hsc_t[r] < 0) hsc_t[r] = 0;
            home_anim |= ease(&hsc[r], hsc_t[r]);
            if (hstrip_state[k] <= 0) {
                int i;
                for (i = 0; i < 6; i++) gfx_rrect(MX + i * (cw + HROW_GAP), y, cw, ch, 8, C_PANEL, 255);
                gfx_text_c(&font_small, W / 2, y + ch / 2 - 6, hstrip_state[k] < 0 ? T("No se pudo cargar esta categor\xc3\xad" "a") : T("Cargando..."), C_DIM);
            } else {
                for (i = 0; i < items; i++) {
                    int x = MX + i * (cw + HROW_GAP) - hsc[r];
                    if (x + cw < 0 || x > W) continue;
                    int foc = home_row == r && i == hstrip_sel[k] && !in_ptr.valid && nav_focus < 0;
                    if (i < n) {
                        const kstream_t *s = &L->v[i];
                        int hov = wide_card(s, x, y, cw, ch, foc, 1);
                        gfx_text_fit(&font_small, x, y + ch + 4, s->name, foc || hov ? C_TEXT : C_DIM, cw);
                        if (hov && pin) { hstrip_sel[k] = i; home_row = r; }
                        if (pin && ui_click(x, y, cw, ch + 20)) { h_act = HA_STRIP; h_arg = k * 100 + i; }
                    } else {
                        int hov = pin && ui_hover(x, y, cw, ch);
                        gfx_rrect(x, y, cw, ch, 8, hov || foc ? C_PANEL2 : C_PANEL, 255);
                        gfx_icon(IC_PLAY, x + cw / 2, y + ch / 2 - 12, 16, C_ACCENT);
                        gfx_text_c(&font_small, x + cw / 2, y + ch / 2 + 4, T("Ver categor\xc3\xad" "a"), C_TEXT);
                        if (foc || hov) gfx_rframe(x - 3, y - 3, cw + 6, ch + 6, 10, 3, C_ACCENT, 255);
                        if (hov) { hstrip_sel[k] = i; home_row = r; }
                        if (pin && ui_click(x, y, cw, ch)) { h_act = HA_STRIPALL; h_arg = k; }
                    }
                }
            }
            gfx_noclip();
            row_edge(&hsc_t[r], y, ch, items * (cw + HROW_GAP) + 16, view);
        }
    }
    {   /* interfaz nueva: con el puntero, el borde de abajo baja a la fila siguiente y el de arriba sube a la anterior
           (la pantalla se desplaza sola, una fila cada ~0,4 s) */
        static u64 band_t = 0;
        int edge = in_ptr.valid ? 0 : in_ptr_edge();   /* IR perdido por arriba/abajo: seguir scrolleando hacia ese lado */
        if ((in_ptr.valid || edge) && nav_focus < 0 && (!band_t || ticks_to_millisecs(gettime() - band_t) >= 400)) {
            int nr = home_srow;
            if (edge) nr = home_row_step(home_srow, edge); else
            /* bandas de scroll: abajo desde 34 px sobre la barra de ayuda hasta el borde (SCR_H), arriba desde el borde
             * (y = 0) hasta y = 114; sobre los botones de la barra de ayuda / superior no se scrollea (sus clics siguen igual)
             * r7: pegado al borde de abajo en el medio (ultimos 4 px, lejos de las esquinas; el puntero fuera de la pantalla queda en y=479) se sigue
             * scrolleando aunque haya botones de ayuda debajo: antes en y=479 solo bajaba la fila al pasar por la banda */
            if (in_ptr.y >= SCR_H - 26 - 34 && in_ptr.y < SCR_H && !(in_ptr.y >= SCR_H - 26 && (in_ptr.y < SCR_H - 4 || in_ptr.x < SCR_W / 6 || in_ptr.x > SCR_W - SCR_W / 6) && (ui_hint_hot || in_ptr.x >= ui_hint_x0))) nr = home_row_step(home_srow, 1);
#ifdef KTV_DEMO
            else if (in_ptr.y >= SCR_H - 26) { static u64 lt = 0; if (!lt || ticks_to_millisecs(gettime() - lt) > 1000) { lt = gettime(); dlog("DBG banda: sin scroll sobre la barra de ayuda (ptr %d,%d hot=%d x0=%d)", in_ptr.x, in_ptr.y, ui_hint_hot, ui_hint_x0); } }
#endif
            else if (in_ptr.y >= 0 && in_ptr.y < 78 + 36 && home_srow > 0 && !(in_ptr.y < 44 && tb_hot)) nr = home_row_step(home_srow, -1);
            if (nr != home_srow) {
#ifdef KTV_DEMO
                dlog("DBG banda: fila %d -> %d (ptr %d,%d valid=%d borde=%d)", home_srow, nr, in_ptr.x, in_ptr.y, in_ptr.valid, edge);
#endif
                home_srow = home_row = nr; home_anim = 1; band_t = gettime(); }
        }
    }
    if (in_ptr.valid && nflt) {   /* puntero en los bordes de la fila: desplazarla */
        int y = HROW0_Y + oy;
        if (ui_hover(W - 24, y, 24, HROW_CH) && hsc_t[0] < (nflt + 1) * (HROW_CW + HROW_GAP) - W + MX) { hsc_t[0] += 10; home_anim = 1; }
        if (ui_hover(0, y, 14, HROW_CH) && hsc_t[0] > 0) { hsc_t[0] -= 10; home_anim = 1; }
    }
    {   /* memoria: al terminar un scroll vertical se sueltan las miniaturas de las filas que quedaron
         * fuera de la pantalla (la fila principal y su fondo incluidos); al volver se piden de nuevo */
        static int settled_srow = 0, settle_n = 0;
        if (home_anim || hv != hv_t) settle_n = 0;
        else if (home_srow != settled_srow && ++settle_n >= 6) {
            char m0[300], m1[300];
            thumbs_mem(m0, sizeof m0);
            thumbs_trim(0);
            thumbs_mem(m1, sizeof m1);
            dlog("inicio: fila %d en pantalla, %s; miniaturas fuera de vista liberadas: antes [%.34s %s] despues [%.34s %s]",
                 home_srow, hero_vis ? "fondo grande visible" : "fondo grande oculto (no se dibuja)", m0, strstr(m0, "mem2_free") ? strstr(m0, "mem2_free") : "", m1, strstr(m1, "mem2_free") ? strstr(m1, "mem2_free") : "");
            settled_srow = home_srow; settle_n = 0;
        }
    }
    int tb = topbar();
    if (tb) h_act = 100 + tb;
    demo_notice();
    {
        char lb[48];
        const char *hb[] = { "A", T("Seleccionar"), "B", T("Ajustes"), "+", T("Categor\xc3\xad" "as"), "1", T("Buscar"), "2", T("Actualizar"), "-", home_lang_hint(lb, sizeof lb) };
        int k = ui_hint_bar(hb, gfx_widescreen() ? 6 : 5);
        if (k == 1) h_act = HA_SETTINGS; else if (k == 2) h_act = 100 + TB_BROWSE; else if (k == 3) h_act = 100 + TB_SEARCH;
        else if (k == 4) h_act = HA_REFRESH; else if (k == 5) h_act = HA_LANG;
    }
    ui_draw_toast(SCR_H - 34);
}

/* ---------------------------------------------------------------- En vivo: grilla (la de la v1.3) */
static int card_pos(int i, int *x, int *y) {
    *x = MX + (i % COLS) * (CW + CGAP_X);
    *y = GRID_Y + (i / COLS) * (CH + CGAP_Y) - scroll;
    return *y + CH >= GRID_Y && *y < SCR_H - 26;
}
static int draw_card(const kstream_t *s, int x, int y, int focus) {
    int hov = ui_hover(x, y, CW, CH);
    int ease = wii_fx_ease(wii_fx_rect_id(x, y, CW, CH), hov || focus);
    int dy = (ease * 3 + 127) / 255;
    int cy = y - dy;
    const kimg_t *im = thumb_get(s->thumb);
    if (im) blit_cover(im, x, cy, CW, TH, 8);
    else { gfx_rrect(x, cy, CW, TH, 8, gfx_mix(s->color, C_BG, 120), 255); gfx_text_c(&font_big, x + CW / 2, cy + TH / 2 - 18, s->shortn, 0xFFFFFF); }
    if (ease > 0) wii_fx_gloss(x, cy, CW, TH, 8, (ease * 32) / 255);
    live_badge(x + 8, cy + 8);
    view_badge(x + 8, cy + TH - 26, s->viewers);
    if (s->mature) { gfx_rrect(x + CW - 36, cy + 8, 28, 17, 4, C_LIVE, 255); gfx_text(&font_small, x + CW - 31, cy + 9, "+18", 0xFFFFFF); }
    if (ease > 0) gfx_rframe(x - 3, cy - 3, CW + 6, TH + 6, 10, 3, C_ACCENT, ease);
    int my = y + TH + 8;
    avatar(s, s->avatar, x, my, 28, 0);
    gfx_text_fit(&font_bold, x + 36, my - 2, s->title[0] ? s->title : T("(sin t\xc3\xadtulo)"), hov || focus ? C_TEXT : 0xE6E6E6, CW - 38);
    char line[120]; snprintf(line, sizeof line, "%s%s%s", s->name, s->cat[0] ? " \xc2\xb7 " : "", s->cat);
    gfx_text_fit(&font_small, x + 36, my + 17, line, C_DIM, CW - 38);
    return ui_click(x, y, CW, CH);
}
static int draw_more(int x, int y, int focus) {
    int hov = ui_hover(x, y, CW, TH);
    int ease = wii_fx_ease(wii_fx_rect_id(x, y, CW, TH), hov || focus);
    gfx_rrect(x, y, CW, TH, 8, gfx_mix(C_PANEL, C_PANEL2, ease), 255);
    wii_fx_gloss(x, y, CW, TH, 8, 14 + (ease * 18) / 255);
    if (ease > 0) gfx_rframe(x - 3, y - 3, CW + 6, TH + 6, 10, 3, C_ACCENT, ease);
    gfx_icon(IC_DOWN, x + CW / 2, y + TH / 2 - 14, 22, C_ACCENT);
    gfx_text_c(&font_bold, x + CW / 2, y + TH / 2 + 4, T("Mostrar m\xc3\xa1s"), C_TEXT);
    return ui_click(x, y, CW, TH);
}
static void ensure_visible(void) {
    int row = sel / COLS;
    int top = row * (CH + CGAP_Y), bot = top + CH;
    if (top < scroll_t) scroll_t = top;
    if (bot > scroll_t + GRID_H - 8) scroll_t = bot - GRID_H + 8;
}
static void draw_live(void) {
    int i;
    gfx_clear(C_BG);
    char ttl[160];
    if (active_category.id) snprintf(ttl, sizeof ttl, "%s", active_category.name);
    else snprintf(ttl, sizeof ttl, "%s", T("Canales en vivo"));
    gfx_circle(MX + 5, HDR_Y + 10, 5, C_ACCENT, 255);
    text_bold(&font_title, MX + 16, HDR_Y - 3, ttl, C_TEXT);
    int lx = MX + 16 + gfx_text_w(&font_title, ttl) + 14;
    char lab[40]; snprintf(lab, sizeof(lab), T("Idioma: %s"), k_lang_name(k_lang));
    int lw = chip(lx, HDR_Y, lab, 1, 0);
    if (ui_click(lx, HDR_Y, lw, 20)) h_act = HA_LANG;
    if (ui_button(MX + MW - 100, HDR_Y - 2, 100, 26, T("Actualizar"), 0, BS_NORMAL, 0)) h_act = HA_REFRESH;
    int cx = MX;
    if (active_category.id) {
        char label[160]; snprintf(label, sizeof(label), T("%s - %d directos cargados"), active_category.name, live.n);
        gfx_text_fit(&font_small, MX, CHIP_Y, label, C_DIM, MW);
    }
    for (i = 0; !active_category.id && i <= ncats; i++) {
        const char *t = i ? cats[i - 1] : T("Todas");
        int w = gfx_text_w(&font_small, t) + 16;
        if (cx + w > MX + MW) break;
        chip(cx, CHIP_Y, t, cat_sel == i, 0);
        if (ui_click(cx, CHIP_Y, w, 20)) { h_act = HA_CAT; h_arg = i; }
        cx += w + 6;
    }
    int ncards = nflt + (live_more ? 1 : 0);
    int rows = (ncards + COLS - 1) / COLS;
    int content = rows * (CH + CGAP_Y);
    int maxs = content > GRID_H - 8 ? content - GRID_H + 8 : 0;
    if (scroll_t > maxs) scroll_t = maxs;
    if (scroll_t < 0) scroll_t = 0;
    scroll += (scroll_t - scroll) / 3;
    if (abs(scroll_t - scroll) < 3) scroll = scroll_t;
    gfx_clip(0, GRID_Y - 6, SCR_W, GRID_H + 6);
    for (i = 0; i < ncards; i++) {
        int x, y;
        if (!card_pos(i, &x, &y)) continue;
        u32 save = UI.down;
        if (in_ptr.y < GRID_Y - 6) UI.down &= ~WPAD_BUTTON_A;
        int foc = i == sel && !in_ptr.valid && nav_focus < 0;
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
        if (ui_hover(MX, SCR_H - 48, MW, 22) && scroll_t < maxs) scroll_t += 6;
        if (ui_hover(MX, GRID_Y - 4, MW, 14) && scroll_t > 0) scroll_t -= 6;
    }
    int tb = topbar();
    if (tb) h_act = 100 + tb;
    demo_notice();
    {
        char lb[48];
        const char *hb[] = { "A", T("Abrir canal"), "B", T("Ajustes"), "+", T("Categor\xc3\xad" "as"), "1", T("Buscar"), "2", T("Actualizar"), "-", home_lang_hint(lb, sizeof lb) };
        int k = ui_hint_bar(hb, gfx_widescreen() ? 6 : 5);
        if (k == 1) h_act = HA_SETTINGS; else if (k == 2) h_act = 100 + TB_BROWSE; else if (k == 3) h_act = 100 + TB_SEARCH;
        else if (k == 4) h_act = HA_REFRESH; else if (k == 5) h_act = HA_LANG;
    }
    ui_draw_toast(SCR_H - 34);
}

/* ---------------------------------------------------------------- Seguidos (favoritos SD) */
#define FOL_MAX 24
static kstream_t *fol = NULL;        /* MEM2 (24 x kstream_t no entra comodo en MEM1) */
static int nfol = 0, fol_loaded = 0, frow = 0, fsel[3] = { 0, 0, 0 }, fsc[3] = { 0, 0, 0 }, fsc_t[3] = { 0, 0, 0 };
static char fol_sig[FOL_MAX * 48 + 4];
static int fol_act = 0, fol_arg = 0;
static int fol_live_idx[FOL_MAX], fol_off_idx[FOL_MAX], nfl = 0, nfo = 0;
static char fcats[8][48], fcatsart[8][768]; static int nfcat = 0;
static void follow_index(void) {
    int i, j;
    nfl = nfo = 0;
    for (i = 0; i < nfol; i++) { if (fol[i].live > 0) fol_live_idx[nfl++] = i; else fol_off_idx[nfo++] = i; }
    nfcat = 0;
    for (i = 0; i < nfl && nfcat < 8; i++) {
        const kstream_t *s = &fol[fol_live_idx[i]];
        if (!s->cat[0]) continue;
        for (j = 0; j < nfcat; j++) if (!strcmp(fcats[j], s->cat)) break;
        if (j == nfcat) { snprintf(fcats[nfcat], 48, "%s", s->cat); snprintf(fcatsart[nfcat], 768, "%s", s->catart); nfcat++; }
    }
    for (i = 0; i < ncats && nfcat < 8; i++) {   /* completar con las categorias del inicio */
        for (j = 0; j < nfcat; j++) if (!strcmp(fcats[j], cats[i])) break;
        if (j == nfcat) { snprintf(fcats[nfcat], 48, "%s", cats[i]); snprintf(fcatsart[nfcat], 768, "%s", catsart[i]); nfcat++; }
    }
}
static void load_follows(void) {
    char favs[FOL_MAX][48], err[220], msg[120];
    int n = social_favorites(favs, FOL_MAX), i, j;
    if (!fol) fol = kickwii_mem2_alloc(FOL_MAX * sizeof(kstream_t), 32);
    if (!fol) { fol_loaded = 1; nfol = 0; follow_index(); return; }
    fol_sig[0] = 0;
    for (i = 0; i < n; i++) { strncat(fol_sig, favs[i], sizeof(fol_sig) - strlen(fol_sig) - 2); strcat(fol_sig, ","); }
    nfol = 0;
    for (i = 0; i < n; i++) {
        kstream_t *s = &fol[nfol];
        memset(s, 0, sizeof *s);
        for (j = 0; j < live.n; j++) if (!strcasecmp(live.v[j].slug, favs[i])) break;
        if (j < live.n) { *s = live.v[j]; nfol++; continue; }
        snprintf(s->slug, sizeof s->slug, "%s", favs[i]);
        snprintf(msg, sizeof msg, T("Cargando seguidos (%d/%d)..."), i + 1, n);
        sui_busy("KickWii", msg);
        int r; err[0] = 0; BUSY(r = kw_channel(favs[i], s, err, sizeof(err)));
        if (r < 0) { s->live = 0; if (!s->name[0]) snprintf(s->name, sizeof s->name, "%s", favs[i]); kstream_style(s); }
        if (!s->name[0]) snprintf(s->name, sizeof s->name, "%s", s->slug);
        if (hidden_by_filter(s)) continue;
        nfol++;
    }
    sui_busy_end();
    fol_loaded = 1;
    follow_index();
    frow = nfl ? 0 : (nfcat ? 1 : 2);
    fsel[0] = fsel[1] = fsel[2] = 0;
    LOG("follows: n=%d live=%d off=%d", nfol, nfl, nfo);
}
static int follow_changed(void) {
    char favs[FOL_MAX][48], sig[sizeof fol_sig]; int n = social_favorites(favs, FOL_MAX), i;
    sig[0] = 0;
    for (i = 0; i < n; i++) { strncat(sig, favs[i], sizeof(sig) - strlen(sig) - 2); strcat(sig, ","); }
    return strcmp(sig, fol_sig) != 0;
}
static int frow_n(int r) { return r == 0 ? nfl : (r == 1 ? nfcat : nfo); }
static void draw_follow(void) {
    int W = SCR_W, i, wide = gfx_widescreen();
    gfx_clear(C_BG);
    int view = W - MX;
    /* fila 0: canales en vivo */
    int lw = wide ? 262 : 196, lh = lw * 9 / 16, y0 = 80;
    row_title_pair(MX, y0 - 24, T("Canales| en vivo"));
    if (!nfl) gfx_text(&font_small, MX, y0 + 8, fol_loaded ? (nfol ? T("Ninguno de tus favoritos est\xc3\xa1 en vivo ahora.") : T("Todav\xc3\xad" "a no hay favoritos. Abr\xc3\xad un canal > Seguir > Guardar favorito SD/USB.")) : T("Cargando..."), C_DIM);
    {
        int fx = fsel[0] * (lw + 14);
        if (!in_ptr.valid) {   /* cruceta: la tarjeta enfocada siempre a la vista (con puntero manda row_edge) */
            if (fx < fsc_t[0]) fsc_t[0] = fx;
            if (fx + lw > fsc_t[0] + view - 16) fsc_t[0] = fx + lw - view + 16;
        }
        home_anim = ease(&fsc[0], fsc_t[0]);
        gfx_clip(0, 50, W, SCR_H - 76);
        for (i = 0; i < nfl; i++) {
            const kstream_t *s = &fol[fol_live_idx[i]];
            int x = MX + i * (lw + 14) - fsc[0];
            if (x + lw < 0 || x > W) continue;
            int foc = frow == 0 && fsel[0] == i && !in_ptr.valid && nav_focus < 0;
            int hov = wide_card(s, x, y0, lw, lh, foc, 1);
            gfx_vgrad_a(x, y0 + lh - 52, lw, 52, 0x000000, 0, 210);
            avatar(s, s->avatar, x + 8, y0 + lh - 44, 36, 1);
            text_bold(&font_bold, x + 52, y0 + lh - 44, s->name, C_TEXT);
            gfx_text_fit(&font_small, x + 52, y0 + lh - 24, s->title, C_DIM, lw - 60);
            if (foc || hov) gfx_rframe(x - 3, y0 - 3, lw + 6, lh + 6, 10, 3, C_ACCENT, 255);
            if (hov && in_ptr.valid) { frow = 0; fsel[0] = i; }
            if (ui_click(x, y0, lw, lh)) { fol_act = 1; fol_arg = i; }
        }
        gfx_noclip();
        row_edge(&fsc_t[0], y0, lh, nfl * (lw + 14) + 16, view);
    }
    /* fila 1: categorias */
    int cy = y0 + lh + 32, cw = wide ? 120 : 104, chh = wide ? 86 : 76;
    row_title(MX, cy - 24, T("Categor\xc3\xad" "as"), "");
    {
        int fx = fsel[1] * (cw + 12);
        if (!in_ptr.valid) {
            if (fx < fsc_t[1]) fsc_t[1] = fx;
            if (fx + cw > fsc_t[1] + view - 16) fsc_t[1] = fx + cw - view + 16;
        }
        home_anim |= ease(&fsc[1], fsc_t[1]);
        gfx_clip(0, cy - 4, W, chh + 8);
        for (i = 0; i < nfcat; i++) {
            int x = MX + i * (cw + 12) - fsc[1];
            if (x + cw < 0 || x > W) continue;
            int foc = frow == 1 && fsel[1] == i && !in_ptr.valid && nav_focus < 0;
            int hov = cat_card(fcats[i], fcatsart[i], x, cy, cw, chh, foc, 0);
            if (hov && in_ptr.valid) { frow = 1; fsel[1] = i; }
            if (ui_click(x, cy, cw, chh)) { fol_act = 2; fol_arg = i; }
        }
        gfx_noclip();
        row_edge(&fsc_t[1], cy, chh, nfcat * (cw + 12) + 16, view);
    }
    /* fila 2: desconectados (avatares redondos) */
    int oy = cy + chh + 30, d = wide ? 54 : 50, step = d + (wide ? 34 : 24);
    int ow = W - MX - (wide ? 290 : 16);
    row_title(MX, oy - 22, T("Canales desconectados"), "");
    {
        int fx = fsel[2] * step;
        if (!in_ptr.valid) {
            if (fx < fsc_t[2]) fsc_t[2] = fx;
            if (fx + step > fsc_t[2] + ow) fsc_t[2] = fx + step - ow;
        }
        home_anim |= ease(&fsc[2], fsc_t[2]);
        gfx_clip(0, oy - 4, MX + ow, d + 30);
        for (i = 0; i < nfo; i++) {
            const kstream_t *s = &fol[fol_off_idx[i]];
            int cxl = MX + i * step - fsc[2], x = cxl + (step - d) / 2;
            if (cxl + step < 0 || cxl > MX + ow) continue;
            int foc = frow == 2 && fsel[2] == i && !in_ptr.valid && nav_focus < 0, hov = ui_hover(x, oy, d, d + 18);
            if (foc || hov) gfx_circle(x + d / 2, oy + d / 2, d / 2 + 4, C_ACCENT, 255);
            avatar(s, s->avatar, x, oy, d, 0);
            int nw = gfx_text_w(&font_small, s->name); if (nw > step - 4) nw = step - 4;
            gfx_text_fit(&font_small, cxl + (step - nw) / 2, oy + d + 3, s->name, foc || hov ? C_TEXT : C_DIM, step - 4);
            if (hov && in_ptr.valid) { frow = 2; fsel[2] = i; }
            if (ui_click(x, oy, d, d + 18)) { fol_act = 3; fol_arg = i; }
        }
        gfx_noclip();
        if (!nfo && fol_loaded) gfx_text(&font_small, MX, oy + 16, T("(ninguno)"), C_FAINT);
    }
    if (wide) {   /* recuadro de ayuda como en el concepto */
        int bx = W - 282, by = oy + 4, bw = 266, bh = 38;
        gfx_rrect(bx, by, bw, bh, 8, C_PANEL, 255);
        gfx_text_fit(&font_small, bx + 10, by + 3, T("Favoritos SD/USB: marcadores locales,"), C_DIM, bw - 20);
        gfx_text_fit(&font_small, bx + 10, by + 19, T("no son follows de tu cuenta Kick."), C_FAINT, bw - 20);
    }
    int tb = topbar();
    if (tb) fol_act = 100 + tb;
    {
        const char *hb[] = { "A", T("Seleccionar"), "B", T("Volver"), "2", T("Actualizar"), "+", T("Categor\xc3\xad" "as"), "1", T("Buscar") };
        int k = ui_hint_bar(hb, 5);
        if (k == 1) fol_act = 5; else if (k == 2) fol_act = 4; else if (k == 3) fol_act = 100 + TB_BROWSE; else if (k == 4) fol_act = 100 + TB_SEARCH;
    }
    ui_draw_toast(SCR_H - 34);
}

/* ---------------------------------------------------------------- busqueda */
static int s_act = 0, s_arg = 0, s_typing = 0;
static int valid_slug(const char *s) {
    int i;
    if (!s[0] || strlen(s) > 40) return 0;
    for (i = 0; s[i]; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-') return 0;
    return 1;
}
/* fila de abajo: directos de los resultados o, sin busqueda, los destacados del inicio */
static const kstream_t *srow[12]; static int nsrow = 0, srow_feat = 0;
static void search_rows(void) {
    int i; nsrow = 0; srow_feat = 0;
    for (i = 0; i < results.n && nsrow < 12; i++) if (results.v[i].live > 0 && !hidden_by_filter(&results.v[i])) srow[nsrow++] = &results.v[i];
    if (!nsrow) { srow_feat = 1; for (i = 0; i < nflt && nsrow < 12; i++) { const kstream_t *s = filtered_stream(i); if (s) srow[nsrow++] = s; } }
}
static int search_extra(void) { return valid_slug(search_q) ? 1 : 0; }
static void draw_search(void) {
    int W = SCR_W, i, wide = gfx_widescreen();
    gfx_clear(C_BG);
    search_rows();
    int lpw = wide ? 300 : 250, rx = 16 + lpw + 26, rw = W - rx - 12;
    if (!s_typing && sui_kb_side_preview(search_q)) s_act = 2;
    int extra = search_extra(), n = results.n + extra;
    if (rsel >= n + nsrow) rsel = n + nsrow - 1;
    if (rsel < 0) rsel = 0;
    /* canales: avatares redondos */
    int y = 84, d = 64, step = wide ? 98 : 86, vis = rw / step;
    if (vis < 1) vis = 1;
    char tl[96];
    if (search_q[0]) snprintf(tl, sizeof tl, T(" para \"%s\""), search_q); else tl[0] = 0;
    row_title(rx, 56, T("Canales"), tl);
    if (rsel < n) { if (rsel < rscroll) rscroll = rsel; if (rsel >= rscroll + vis) rscroll = rsel - vis + 1; }
    if (rscroll > (n > vis ? n - vis : 0)) rscroll = n > vis ? n - vis : 0;
    if (rscroll < 0) rscroll = 0;
    for (i = 0; i < vis && rscroll + i < n; i++) {
        int k = rscroll + i, x = rx + i * step + (step - d) / 2;
        int foc = k == rsel && !in_ptr.valid && nav_focus < 0 && !s_typing, hov = ui_hover(x - 8, y - 4, d + 16, d + 52);
        if (extra && k == 0) {
            if (foc || hov) gfx_circle(x + d / 2, y + d / 2, d / 2 + 4, C_ACCENT, 255);
            gfx_circle(x + d / 2, y + d / 2, d / 2, C_PANEL2, 255);
            gfx_icon(IC_PLAY, x + d / 2 + 2, y + d / 2, 22, C_ACCENT);
            gfx_text_fit(&font_small, rx + i * step + 2, y + d + 10, T("Ir directo a"), C_TEXT, step - 4);
            char g[64]; snprintf(g, sizeof g, "kick.com/%s", search_q);
            gfx_text_fit(&font_small, rx + i * step + 2, y + d + 26, g, C_DIM, step - 4);
        } else {
            const kstream_t *s = &results.v[k - extra];
            if (foc || hov) gfx_circle(x + d / 2, y + d / 2, d / 2 + 5, C_ACCENT, 255);
            else if (s->live > 0) gfx_ring(x + d / 2, y + d / 2, d / 2 + 3, 2, C_ACCENT, 255);
            avatar(s, s->avatar, x, y, d, 0);
            if (s->live > 0) { const char *lt = T("EN VIVO"); int lw = gfx_text_w(&font_small, lt) + 10; gfx_rrect(x + d / 2 - lw / 2, y + d - 9, lw, 16, 3, C_ACCENT, 255); text_bold(&font_small, x + d / 2 - lw / 2 + 5, y + d - 9, lt, C_DARK); }
            int nw = gfx_text_w(&font_small, s->name); if (nw > step - 4) nw = step - 4;
            gfx_text_fit(&font_small, rx + i * step + (step - nw) / 2, y + d + 10, s->name, C_TEXT, step - 4);
            char f[48], v[24]; fmt_k(s->followers, v, sizeof(v)); snprintf(f, sizeof(f), T("%s seguidores"), v);
            int fw = gfx_text_w(&font_small, f); if (fw > step - 4) fw = step - 4;
            gfx_text_fit(&font_small, rx + i * step + (step - fw) / 2, y + d + 26, f, C_FAINT, step - 4);
        }
        if (ui_click(x - 8, y - 4, d + 16, d + 52)) { s_act = 1; s_arg = k; }
        if (hov) rsel = k;
    }
    if (!n) gfx_text_fit(&font_body, rx, y + 20, search_err[0] ? search_err : (search_q[0] ? T("Sin resultados") : T("Escrib\xc3\xad el nombre de un canal o su slug (kick.com/slug).")), C_DIM, rw);
    /* directos */
    int ly = y + d + 76, cw = (rw - 2 * 12) / 3, chh = cw * 9 / 16;
    row_title_pair(rx, ly - 24, srow_feat ? T("Directos| destacados") : T("Transmisiones| en vivo"));
    {
        int first = rsel >= n ? (rsel - n) - 2 : 0; if (first < 0) first = 0;
        for (i = 0; i < 3 && first + i < nsrow; i++) {
            int k = first + i, x = rx + i * (cw + 12);
            int foc = rsel == n + k && !in_ptr.valid && nav_focus < 0 && !s_typing;   /* con el teclado activo el foco es del teclado */
            int hov = wide_card(srow[k], x, ly, cw, chh, foc, 0);
            live_badge(x + 6, ly + 6);
            gfx_text_fit(&font_small, x, ly + chh + 4, srow[k]->name, foc || hov ? C_TEXT : C_DIM, cw);
            gfx_text_fit(&font_small, x, ly + chh + 20, srow[k]->title, C_FAINT, cw);
            if (ui_click(x, ly, cw, chh + 34)) { s_act = 3; s_arg = k; }
            if (hov) rsel = n + k;
        }
    }
    int tb = topbar();
    if (tb) s_act = 100 + tb;
    if (!s_typing) {
        const char *hb[] = { "A", T("Abrir canal"), "B", T("Volver"), "1", T("Nueva b\xc3\xbasqueda"), "+", T("Categor\xc3\xad" "as") };
        int k = ui_hint_bar(hb, 4);
        if (k == 1) s_act = 4; else if (k == 2) s_act = 2; else if (k == 3) s_act = 100 + TB_BROWSE;
    }
    ui_draw_toast(SCR_H - 34);
}


static void do_search(void) {
    char q[48];
    int back = screen;
    snprintf(q, sizeof(q), "%s", search_q);
    screen = SCR_SEARCH; s_typing = 1; sui_kb_side = 1; nav_focus = -1;
    ui_set_backdrop(draw_search);
    int ok = sui_text_input(T("Buscar en Kick"), T("Escrib\xc3\xad el nombre de un canal o su slug (kick.com/slug). +: buscar"), q, sizeof(q) - 1);
    s_typing = 0; sui_kb_side = 0;
    {   /* interfaz nueva: se salio del teclado hacia el contenido (sin buscar) */
        int ex = sui_kb_side_exit; sui_kb_side_exit = 0;
        if (ex) { screen = SCR_SEARCH; if (ex == 2) rsel = 0; else in_inject_btn(WPAD_BUTTON_A); return; }
    }
    char *p = q; while (*p == ' ') p++;
    int n = strlen(p); while (n && p[n - 1] == ' ') p[--n] = 0;
    if (!ok || !*p) { if (!search_q[0] && back != SCR_SEARCH) screen = back; return; }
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
        if (!v->playable) gfx_rect_a(x, y, cw, th, 0x000000, 150);
        if (v->subonly) {   /* v1.7: VOD solo para suscriptores (se abre con la cuenta vinculada si estas suscrito) */
            int nw = gfx_text_w(&font_small, "SUB") + 10;
            gfx_rrect(x + cw - nw - 4, y + 4, nw, 17, 3, C_ACCENT, 240); gfx_text(&font_small, x + cw - nw + 1, y + 5, "SUB", C_DARK);
        } else if (!v->playable) {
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
#define BR_Y 78
static void draw_browse(void) {
    browse_sync(); browse_edge_scroll(); browse_visible(); kc_status st; kc_status_get(&st);
    gfx_clear(C_BG);
    char label[180];
    kc_group groups[24]; int ng = kc_groups(groups, 24, k_show_mature); const char *gn = T("Todos los grupos");
    for (int i = 0; i < ng; i++) if (groups[i].id == browse_group) gn = groups[i].name;
    if (st.running) snprintf(label, sizeof(label), T("Cargando: %d categorías / %d - página %d"), st.count, st.total, st.pages);
    else if (st.error[0] && !st.limited) snprintf(label, sizeof(label), T("Carga parcial: %d de %d. 2 / Actualizar: reintentar"), st.count, st.total);
    else if (st.limited) snprintf(label, sizeof(label), T("%d de %d: límite Kick %d páginas - %d visibles"), st.count, st.total, st.pages, browse_n);
    else snprintf(label, sizeof(label), T("%d disponibles - %d visibles - por espectadores"), st.count, browse_n);
    /* filtros activos (grupo / busqueda) como chips; el resto de la linea, estado del catalogo */
    int cx = MX;
    if (browse_group) { int w = chip(cx, 52, gn, 1, 200); if (ui_click(cx, 52, w, 20)) b_act = 3; cx += w + 6; }
    if (browse_query[0]) { char q[90]; snprintf(q, sizeof q, "\"%s\"", browse_query); int w = chip(cx, 52, q, 1, 200); if (ui_click(cx, 52, w, 20)) b_act = 2; cx += w + 6; }
    gfx_text_fit(&font_small, cx + 2, 54, label, C_FAINT, MX + MW - cx - 2);
    int first = browse_top * BCOLS, last = first + BCOLS * 3;
    gfx_clip(0, BR_Y - 6, SCR_W, SCR_H - 26 - (BR_Y - 6));
    for (int i = first; i < browse_n && i < last; i++) {
        kc_category c; if (!kc_get(browse_ids[i], &c)) continue;
        int x = MX + (i % BCOLS) * (BCW + 12), y = BR_Y + (i / BCOLS - browse_top) * (BCH + 12);
        int foc = i == bsel && !in_ptr.valid && nav_focus < 0;
        int hov = cat_card(c.name, c.art, x, y, BCW, BCH, foc, 0);
        if (foc || hov) {
            char count[24], line[64]; fmt_k(c.viewers, count, sizeof(count)); snprintf(line, sizeof(line), T("%s espectadores"), count);
            int lw = gfx_text_w(&font_small, line) + 12;
            gfx_rrect(x + 6, y + 6, lw, 18, 4, 0x000000, 200); gfx_text(&font_small, x + 12, y + 7, line, C_TEXT);
        }
        if (ui_click(x, y, BCW, BCH) && y + BCH <= SCR_H - 26) { bsel = i; b_act = 1; }
    }
    gfx_noclip();
    if (!browse_n) gfx_text_fit(&font_body, MX, 175, st.running ? T("Buscando categorías públicas...") : (st.error[0] && !st.limited) ? st.error : T("Sin resultados. Cambiá el grupo, la búsqueda o el filtro +18."), C_DIM, MW);
    int tb = topbar(); if (tb) b_act = 100 + tb;
    {
        const char *hb[] = { "A", T("Canales"), "B", T("Inicio"), "1", T("Buscar categoría"), "-", T("Grupo"), "2", T("Actualizar") };
        int k = ui_hint_bar(hb, 5);
        if (k == 1) b_act = 5; else if (k == 2) b_act = 2; else if (k == 3) b_act = 3; else if (k == 4) b_act = 4;
    }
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
    active_category=c;cat_sel=sel=scroll=scroll_t=0;screen=SCR_LIVE;load_live(1);
}
/* ---------------------------------------------------------------- pagina de canal */
static int c_act = 0, c_arg = 0;
#define CF_CLIPS 10                 /* foco del boton Clips en la pagina de canal */
static void draw_channel(void) {
    const kstream_t *s = &chan;
    char v[24], line[200];
    int W = SCR_W, wide = gfx_widescreen();
    gfx_clear(0x000000);
    /* destacado: miniatura del directo (o el banner del canal si esta offline) */
    {
        const kimg_t *im = NULL;
        if (s->live > 0) { char hd[768]; hd_thumb(s->thumb, hd, sizeof hd); im = thumb_get(hd); if (!im) im = thumb_get(s->thumb); }
        if (!im) im = thumb_get(s->banner);
        if (!im && s->live <= 0) im = thumb_get(s->thumb);
        if (im) draw_hero(im, wide ? SCR_H : 360);
        else gfx_vgrad(0, 0, W, 300, gfx_mix(s->color, 0, 120), 0);
    }
    int iy = 112;
    if (s->live > 0) { int lw = live_badge(16, 62); view_badge(16 + lw + 6, 62, s->viewers); }
    else chip(16, 62, T("Offline"), 0, 0);
    avatar(s, s->avatar, 16, iy, 64, s->live > 0);
    int nx = 94;
    text_bold(&font_title, nx, iy + 2, s->name, C_TEXT);
    int nw = gfx_text_w(&font_title, s->name) + 1;
    if (s->verified) { gfx_circle(nx + nw + 12, iy + 15, 8, C_ACCENT, 255); gfx_icon(IC_OK, nx + nw + 12, iy + 15, 10, C_DARK); }
    fmt_count(s->followers, v, sizeof(v));
    snprintf(line, sizeof(line), T("%s seguidores%s"), v, s->mock ? T("   \xc2\xb7  [DEMO]") : "");
    if (s->cat[0]) { int l = strlen(line); snprintf(line + l, sizeof(line) - l, " \xc2\xb7 %s", s->cat); }
    if (s->lang[0]) { int l = strlen(line); snprintf(line + l, sizeof(line) - l, " \xc2\xb7 %s", s->lang); }
    gfx_text_fit(&font_body, nx, iy + 30, line, C_DIM, W * 62 / 100);
    if (s->mature) { gfx_rrect(nx, iy + 52, 34, 18, 4, C_LIVE, 255); gfx_text(&font_small, nx + 7, iy + 53, "+18", 0xFFFFFF); nx += 40; }
    {
        char **ln; int n = ui_wrap(&font_bold, s->live > 0 ? (s->title[0] ? s->title : T("(sin t\xc3\xadtulo)")) : (chan_err[0] ? chan_err : T("El canal no est\xc3\xa1 en vivo.")), W * 62 / 100, &ln), k;
        for (k = 0; k < n && k < 2; k++) text_bold(&font_bold, 94, iy + 74 + k * 19 - (s->mature ? 0 : 20), ln[k], C_TEXT);
        for (k = 0; k < n; k++) free(ln[k]);
        free(ln);
    }
    if (s->live > 0) {
        char since[40]; fmt_since(s->start, since, sizeof(since));
        fmt_count(s->viewers, v, sizeof(v));
        snprintf(line, sizeof(line), T("%s espectadores%s%s"), v, since[0] ? "  \xc2\xb7  " : "", since);
        gfx_circle(100, iy + 101 + 8, 4, C_ACCENT, 255);
        gfx_text_fit(&font_small, 110, iy + 101, line, C_DIM, W * 60 / 100);
    }
    /* botones (mismo orden de foco que la v1.3: Ver, Modo, Volver, Seguir, Suscribirse) */
    {
        int by = 252, x = 16, bh = 30, w;
        if (s->live > 0) { w = gfx_text_w(&font_bold, T("Ver vivo")) + 50; if (ui_button(x, by, w, bh, T("Ver vivo"), IC_PLAY, BS_ACCENT, chan_focus == 0 && !in_ptr.valid)) c_act = 1; x += w + 10; }
        const char *ml = k_server[0] ? T("Modo") : T("Directo");
        w = gfx_text_w(&font_bold, ml) + 30; if (ui_button(x, by, w, bh, ml, 0, BS_NORMAL, chan_focus == 1 && !in_ptr.valid)) c_act = 2; x += w + 10;
        w = gfx_text_w(&font_bold, T("Volver")) + 50; if (ui_button(x, by, w, bh, T("Volver"), IC_BACK, BS_NORMAL, chan_focus == 2 && !in_ptr.valid)) c_act = 3; x += w + 10;
        const char *sl = social_label(s->slug);
        w = gfx_text_w(&font_bold, sl) + 50; if (ui_button(x, by, w, bh, sl, IC_HEART, BS_NORMAL, chan_focus == 3 && !in_ptr.valid)) c_act = 6; x += w + 10;
        w = gfx_text_w(&font_bold, T("Suscribirse")) + 30; if (x + w <= W - 12 && ui_button(x, by, w, bh, T("Suscribirse"), 0, BS_NORMAL, chan_focus == 4 && !in_ptr.valid)) c_act = 7;
    }
    /* videos recientes: tarjetas anchas, gris + "no disponible" si no se pueden reproducir */
    int vy = 320, gap = 14, vtw = (W - 32 - 3 * gap) / 4, vth = vtw * 9 / 16;
    if (vth > 92) vth = 92;
    row_title_pair(16, vy - 26, T("Videos| recientes"));
    { int cw = gfx_text_w(&font_small, T("Clips")) + 44; if (cw < 96) cw = 96;
      if (ui_button(W - 16 - cw, vy - 30, cw, 24, T("Clips"), IC_PLAY, BS_NORMAL, chan_focus == CF_CLIPS && !in_ptr.valid)) c_act = 8; }
    if (!vods.n) gfx_text_fit(&font_small, 16, vy + 10, vods_err[0] ? vods_err : T("(sin videos con miniatura disponible)"), C_FAINT, W - 32);
    { int k, nv = vods.n < 4 ? vods.n : 4;
      for (k = 0; k < nv; k++) {
        const kvod_t *vd = &vods.v[k];
        int x = 16 + k * (vtw + gap), y = vy;
        int foc = (chan_focus == 6 + k && !in_ptr.valid), hov = ui_hover(x, y, vtw, vth + 20);
        const kimg_t *im = thumb_get(vd->thumb);
        if (im) blit_cover(im, x, y, vtw, vth, 8);
        else { gfx_rrect(x, y, vtw, vth, 8, 0x1F3A14, 255); gfx_icon(IC_PLAY, x + vtw / 2, y + vth / 2, 18, C_DIM); }
        if (vd->subonly) { int sw = gfx_text_w(&font_small, "SUB") + 10; if (!vd->playable) gfx_rect_a(x, y, vtw, vth, 0x000000, 150);
            gfx_rrect(x + vtw - sw - 5, y + 5, sw, 17, 3, C_ACCENT, 240); gfx_text(&font_small, x + vtw - sw, y + 6, "SUB", C_DARK); }
        else if (!vd->playable) {
            gfx_rect_a(x, y, vtw, vth, 0x000000, 150);
            const char *nb = T("no disponible"); int nwb = gfx_text_w(&font_small, nb) + 10;
            if (nwb + 8 < vtw) { int bx = x + (vtw - nwb) / 2, bby = y + vth / 2 - 8; gfx_rrect(bx, bby, nwb, 17, 3, C_WARN, 230); gfx_text(&font_small, bx + 5, bby + 1, nb, C_DARK); }
        }
        char d[24]; fmt_dur(vd->duration, d, sizeof(d));
        int dw = gfx_text_w(&font_small, d) + 8;
        if (vd->duration > 0) { gfx_rrect(x + 5, y + 5, dw, 17, 3, 0x000000, 190); gfx_text(&font_small, x + 9, y + 6, d, 0xFFFFFF); }
        char ag[32]; fmt_ago(vd->created, ag, sizeof(ag));
        if (ag[0]) { int aw = gfx_text_w(&font_small, ag) + 8; gfx_rrect(x + 5, y + vth - 22, aw, 17, 3, 0x000000, 190); gfx_text(&font_small, x + 9, y + vth - 21, ag, 0xFFFFFF); }
        if (foc || hov) gfx_rframe(x - 3, y - 3, vtw + 6, vth + 6, 10, 3, C_ACCENT, 255);
        gfx_text_fit(&font_small, x, y + vth + 5, vd->title[0] ? vd->title : T("(sin t\xc3\xadtulo)"), foc || hov ? C_ACCENT : (vd->playable ? C_TEXT : C_FAINT), vtw);
        if (ui_click(x, y, vtw, vth + 20)) { c_act = 5; c_arg = k; }
      }
    }
    int tb = topbar();
    if (tb) c_act = 100 + tb;
    {
        const char *hb[] = { "A", T("Seleccionar"), "B", T("Volver"), "-", T("Clips"), "2", T("Actualizar"), "+", T("Categor\xc3\xad" "as") };
        int k = ui_hint_bar(hb, 5);
        if (k == 1) c_act = 3; else if (k == 2) c_act = 8; else if (k == 3) c_act = 9; else if (k == 4) c_act = 100 + TB_BROWSE;
    }
    ui_draw_toast(SCR_H - 34);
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
#define BAND_H 58                   /* banda inferior opaca: progreso + botones + ayuda */
#define CHAT_X (gfx_widescreen()?SCR_W-262:428)
#define CHAT_W (SCR_W-CHAT_X)
static void draw_vu(int x, int y, int w, int h) {
    float l = tp_audio_level();
    int n = 16, i, bw = (w - (n - 1) * 2) / n;
    for (i = 0; i < n; i++) {
        int on = l * n > i;
        gfx_rrect(x + i * (bw + 2), y, bw, h, 2, on ? (i > 12 ? C_WARN : C_ACCENT) : C_PANEL2, 255);
    }
}
static void fmt_hms(long t, char *o, int sz) {
    if (t < 0) t = 0;
    if (t >= 3600) snprintf(o, sz, "%ld:%02ld:%02ld", t / 3600, (t / 60) % 60, t % 60);
    else snprintf(o, sz, "%ld:%02ld", t / 60, t % 60);
}
/* segundos desde el inicio del directo (UTC de Kick); -1 si el reloj de la Wii no sirve */
static long live_uptime(const char *start) {
    int Y, M, D, h, m, s;
    if (!start[0] || sscanf(start, "%d-%d-%d%*c%d:%d:%d", &Y, &M, &D, &h, &m, &s) != 6) return -1;
    if (sh_clock_now() < 1700000000L) return -1;
    long t = (long)sh_clock_now() + k_time_off - (days_from_civil(Y, M, D) * 86400L + h * 3600 + m * 60 + s);
    return t >= 0 && t < 86400L * 7 ? t : -1;
}
/* tarjeta arriba a la izquierda (avatar + EN VIVO, nombre, espectadores, titulo, categoria/idioma).
 * Es un "hueco" del video: el video no se dibuja ahi. */
static void draw_info_card(void) {
    const kstream_t *c = &pinfo;
    char v[24], t[64];
    int x = 10, y = 8, maxw = (watch_details ? CHAT_X : SCR_W) - 30;
    int nw = gfx_text_w(&font_title, c->name) + 28 + 60, tw = gfx_text_w(&font_small, c->title);
    int w = 78 + (nw > tw ? nw : tw) + 14;
    if (w > maxw * 70 / 100) w = maxw * 70 / 100;
    if (w < 240) w = 240;
    int h = 80;
    info_card_r = x + w;   /* v1.8: los puntos de la pantalla completa no la pisan */
    gfx_rrect(x, y, w, h, 12, 0x000000, 200);
    gfx_video_mask_rect(x, y, w, h);
    avatar(c, c->avatar, x + 8, y + 6, 54, tp_state() == TP_PLAYING);
    if (watching_media()) { chip(x + 12, y + 56, watching_vod ? T("VOD") : T("Clip"), 1, 0); }
    else { const char *lt = T("EN VIVO"); int lw = gfx_text_w(&font_small, lt) + 12; gfx_rrect(x + 35 - lw / 2, y + 54, lw, 18, 6, C_ACCENT, 255); text_bold(&font_small, x + 35 - lw / 2 + 6, y + 55, lt, C_DARK); }
    int tx = x + 74;
    text_bold(&font_title, tx, y + 4, c->name, C_TEXT);
    int ex = tx + gfx_text_w(&font_title, c->name) + 8;
    if (c->verified) { gfx_circle(ex + 8, y + 16, 8, C_ACCENT, 255); gfx_icon(IC_OK, ex + 8, y + 16, 10, C_DARK); ex += 24; }
    fmt_k(c->viewers, v, sizeof v);
    if (watching_media()) snprintf(t, sizeof t, T("%s vistas"), v); else snprintf(t, sizeof t, "%s", v);
    gfx_icon(IC_USER, ex + 7, y + 16, 12, C_TEXT);
    if (ex + 16 < x + w - 10) gfx_text_fit(&font_small, ex + 16, y + 8, t, C_TEXT, x + w - ex - 22);
    gfx_text_fit(&font_small, tx, y + 32, c->title[0] ? c->title : T("(sin t\xc3\xadtulo)"), C_TEXT, w - 84);
    int cx = tx;
    if (c->cat[0]) { int cw = gfx_text_w(&font_small, c->cat) + 12; if (cw > w - 90) cw = w - 90; gfx_rrect(cx, y + 54, cw, 18, 4, 0x1A1C20, 255); gfx_text_fit(&font_small, cx + 6, y + 55, c->cat, C_ACCENT, cw - 10); cx += cw + 6; }
    if (c->lang[0] && cx + 40 < x + w) { int lw = gfx_text_w(&font_small, c->lang) + 12; gfx_rrect(cx, y + 54, lw, 18, 4, 0x1A1C20, 255); gfx_text(&font_small, cx + 6, y + 55, c->lang, C_TEXT); }
}
/* interfaz nueva: con el chat abierto (sin pantalla completa) la tarjeta grande tapaba media imagen; en su
   lugar una tira fina sobre el borde de abajo del video, con los mismos datos en una linea:
   avatar, nombre, verificado, EN VIVO/VOD, espectadores, titulo, categoria e idioma (si entran). */
#define STRIP_H 30
static void draw_info_strip(void) {
    const kstream_t *c = &pinfo;
    char v[24], t[64];
    int w = CHAT_X, y = SCR_H - BAND_H - STRIP_H, cy = y + STRIP_H / 2, x;
    gfx_rect(0, y, w, STRIP_H, 0x0B0C0E);
    gfx_rect(0, y, w, 1, 0x2A2D33);
    gfx_video_mask_rect(0, y, w, STRIP_H);
    avatar(c, c->avatar, 10, y + 4, STRIP_H - 8, tp_state() == TP_PLAYING);
    x = 10 + STRIP_H - 8 + 8;
    int nmax = w * 30 / 100, nw = gfx_text_w(&font_bold, c->name); if (nw > nmax) nw = nmax;
    gfx_text_fit(&font_bold, x, cy - font_bold.line_h / 2, c->name, C_TEXT, nw); gfx_text_fit(&font_bold, x + 1, cy - font_bold.line_h / 2, c->name, C_TEXT, nw);
    x += nw + 6;
    if (c->verified) { gfx_circle(x + 6, cy, 6, C_ACCENT, 255); gfx_icon(IC_OK, x + 6, cy, 8, C_DARK); x += 16; }
    {
        const char *lt = watching_media() ? (watching_vod ? T("VOD") : T("Clip")) : T("EN VIVO");
        int lw = gfx_text_w(&font_small, lt) + 10;
        gfx_rrect(x, cy - 8, lw, 16, 4, C_ACCENT, 255); text_bold(&font_small, x + 5, cy - 8, lt, C_DARK);
        x += lw + 8;
    }
    fmt_k(c->viewers, v, sizeof v);
    if (watching_media()) snprintf(t, sizeof t, T("%s vistas"), v); else snprintf(t, sizeof t, "%s", v);
    gfx_icon(IC_USER, x + 5, cy, 10, C_DIM); x += 13;
    gfx_text(&font_small, x, cy - font_small.line_h / 2, t, C_TEXT); x += gfx_text_w(&font_small, t) + 10;
    /* derecha: categoria e idioma (chips chicos) */
    int right = w - 8;
    if (c->lang[0]) { int lw = gfx_text_w(&font_small, c->lang) + 10; if (right - lw > x + 120) { right -= lw; gfx_rrect(right, cy - 8, lw, 16, 4, 0x1A1C20, 255); gfx_text(&font_small, right + 5, cy - 8, c->lang, C_TEXT); right -= 4; } }
    if (c->cat[0]) { int cw = gfx_text_w(&font_small, c->cat) + 10; if (cw > 130) cw = 130; if (right - cw > x + 90) { right -= cw; gfx_rrect(right, cy - 8, cw, 16, 4, 0x1A1C20, 255); gfx_text_fit(&font_small, right + 5, cy - 8, c->cat, C_ACCENT, cw - 8); right -= 6; } }
    if (right - x > 30) gfx_text_fit(&font_small, x, cy - font_small.line_h / 2, c->title[0] ? c->title : T("(sin t\xc3\xadtulo)"), C_DIM, right - x - 4);
}
/* botones redondos (corazon = Seguir/Favorito, estrella = Suscribirse, globo = Escribir) */
static int round_btn(int cx, int cy, int icon, const char *tip, int on) {
    int hov = ui_hover(cx - 15, cy - 15, 30, 30);
    gfx_circle(cx, cy, 15, hov ? C_ACCENT : 0x000000, hov ? 255 : 190);
    gfx_ring(cx, cy, 15, 1, on ? C_ACCENT : 0x5A5D63, 255);
    gfx_icon(icon, cx, cy, 14, hov ? C_DARK : C_TEXT);
    if (hov && tip) { int tw = gfx_text_w(&font_small, tip) + 12; gfx_rrect(cx - tw / 2, cy - 40, tw, 18, 4, 0x000000, 220); gfx_text(&font_small, cx - tw / 2 + 6, cy - 39, tip, C_TEXT); }
    return ui_click(cx - 15, cy - 15, 30, 30);
}
/* interfaz nueva: controles de la banda con el puntero (resalte + A) */
enum { KA_PAUSE = 1, KA_MUTE, KA_VOL, KA_LIVE, KA_SEEK, KA_QUAL, KA_LAYOUT, KA_OSD, KA_BTN };
static int kctl_act = 0; static double kctl_val = 0; static u32 kctl_btn = 0;
static int kseek_drag = 0, kvol_drag = 0; static double kdrag_frac = 0;
static int kvol_before = 160;
static int kctl_box(int cx, int cy, int bw, int bh, int act) {
    int x = cx - bw / 2, y = cy - bh / 2, hov = ui_hover(x, y, bw, bh);
    if (hov) { gfx_rrect(x, y, bw, bh, 6, (in_ptr.held & WPAD_BUTTON_A) ? 0x4A4D55 : 0x3A3D44, 255); gfx_rframe(x, y, bw, bh, 6, 1, C_ACCENT, 255); }
    if (ui_click(x, y, bw, bh)) kctl_act = act;
    return hov;
}
static void fmt_neg(double t, char *o, int sz) { long s = (long)(t + 0.5); if (s < 0) s = 0; if (s >= 3600) snprintf(o, sz, "-%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60); else snprintf(o, sz, "-%ld:%02ld", s / 60, s % 60); }
/* chip de calidad: tambien se elige con el puntero */
static void quality_chip(int right, int cy, int big) {
    char q[16];
    if (curpic && tp_has_video()) snprintf(q, sizeof q, "%dp", curpic->h); else snprintf(q, sizeof q, "%s", tp_state() == TP_PLAYING ? T("Audio") : "...");
    const Font *f = big ? &font_bold : &font_small;
    int h = big ? 28 : 20, qw = gfx_text_w(f, q) + (big ? 22 : 16), x = right - qw;
    int hov = ui_hover(x, cy - h / 2, qw, h);
    gfx_rrect(x, cy - h / 2, qw, h, h / 2, hov ? C_ACCENT : 0x000000, hov ? 255 : 200);
    gfx_rframe(x, cy - h / 2, qw, h, h / 2, big ? 2 : 1, C_ACCENT, 255);
    gfx_text_c(f, x + qw / 2, cy - f->line_h / 2, q, hov ? C_DARK : C_TEXT);
    if (hov) { const char *tip = T("Calidad"); int tw = gfx_text_w(&font_small, tip) + 12; gfx_rrect(x + qw / 2 - tw / 2, cy - h / 2 - 22, tw, 18, 4, 0x000000, 220); gfx_text(&font_small, x + qw / 2 - tw / 2 + 6, cy - h / 2 - 21, tip, C_TEXT); }
    if (ui_click(x, cy - h / 2, qw, h)) kctl_act = KA_QUAL;
}
static int quality_chip_w(int big) {
    char q[16];
    if (curpic && tp_has_video()) snprintf(q, sizeof q, "%dp", curpic->h); else snprintf(q, sizeof q, "%s", tp_state() == TP_PLAYING ? T("Audio") : "...");
    return gfx_text_w(big ? &font_bold : &font_small, q) + (big ? 22 : 16);
}
static void watch_buttons(int right, int cy) {
    int x = right - quality_chip_w(1);
    quality_chip(right, cy, 1);
    x -= 26;
    if (round_btn(x, cy, IC_CHAT, T("Escribir"), 0)) chat_write_pressed = 1;
    x -= 38;
    if (round_btn(x, cy, IC_USER, T("Suscribirse"), 0)) watch_social_pressed = 2;
    x -= 38;
    if (round_btn(x, cy, IC_HEART, social_label(pinfo.slug), social_favorite(pinfo.slug))) watch_social_pressed = 1;
}
/* ayuda de abajo: entran los items que caben; un clic en un item hace lo mismo que su boton */
static void band_hints(const char *const *hb, const u32 *act, int n) {
    int i, tot = 0, k = 0;
    for (i = 0; i < n; i++) { int w = 22 + gfx_text_w(&font_small, hb[2 * i + 1]) + 18; if (tot + w > SCR_W - 16) break; tot += w; k++; }
    int hit = ui_hint_bar(hb, k);
    if (hit >= 0 && hit < k) {
        u32 a = act[hit];
        if (a == WPAD_BUTTON_UP) kctl_act = KA_PAUSE;
        else if (a == WPAD_BUTTON_DOWN) kctl_act = KA_LIVE;
        else if (a == WPAD_BUTTON_PLUS) kctl_act = KA_LAYOUT;
        else if (a == WPAD_BUTTON_A) kctl_act = KA_OSD;
        else if (a) { kctl_act = KA_BTN; kctl_btn = a; }
    }
}
/* banda de abajo: pausa, volumen, tiempo / ir al vivo, barra (clip/VOD: buscar) + ayuda */
static void draw_band(void) {
    int y = SCR_H - BAND_H, cy = y + 12, media = watching_media(), paused = tp_paused();
    gfx_rect(0, y, SCR_W, BAND_H, 0x000000);
    char tm[48], st[160];
    double frac = 1.0, dur = 0, pos = 0;
    /* pausa / reanudar */
    kctl_box(22, cy, 24, 22, KA_PAUSE);
    gfx_icon(paused || tp_state() == TP_ENDED ? IC_PLAY : IC_PAUSE, 22, cy, 12, C_TEXT);
    /* volumen: icono (silencio) + barra que se arrastra */
    {
        int v = tp_volume();
        kctl_box(48, cy, 22, 22, KA_MUTE);
        gfx_icon(v > 0 ? IC_VOLUP : IC_VOLDN, 48, cy, 12, v > 0 ? C_TEXT : C_DIM);
        if (v == 0) gfx_rect(40, cy - 1, 16, 2, C_WARN);
        int sx = 62, sw = 52, hov = ui_hover(sx - 4, cy - 9, sw + 8, 18);
        if (hov && (UI.down & WPAD_BUTTON_A) && !UI.consumed) { kvol_drag = 1; UI.consumed = 1; }
        if (kvol_drag) {
            if (!(in_ptr.held & WPAD_BUTTON_A)) kvol_drag = 0;
            else if (in_ptr.valid) { int nv = (in_ptr.x - sx) * 255 / sw; if (nv < 0) nv = 0; if (nv > 255) nv = 255; kctl_act = KA_VOL; kctl_val = nv; v = nv; }
        }
        gfx_rrect(sx, cy - 2, sw, 4, 2, 0x3A3D44, 255);
        gfx_rrect(sx, cy - 2, v * sw / 255 < 4 ? 4 : v * sw / 255, 4, 2, C_ACCENT, 255);
        if (hov || kvol_drag) gfx_circle(sx + v * sw / 255, cy, 6, 0xFFFFFF, 255);
    }
    int tx = 124;
    if (media) {
        dur = tp_duration() > 0 ? tp_duration() : (watching_vod ? cur_vod.duration : cur_clip.duration);
        pos = kseek_drag ? kdrag_frac * dur : tp_position();
        if (pos < 0) pos = 0;
        char a[24], b[24]; fmt_hms((long)pos, a, sizeof a); fmt_hms((long)dur, b, sizeof b);
        snprintf(tm, sizeof tm, "%s / %s", a, b);
        frac = dur > 0 ? pos / dur : 0; if (frac > 1) frac = 1;
        text_bold(&font_bold, tx, y + 3, tm, C_TEXT);
        tx += gfx_text_w(&font_bold, tm) + 16;
    } else if (paused || tp_live_delay() >= 2) {
        /* detras del vivo (solo por la pausa; no hay retroceso): boton para volver */
        char dl[20]; fmt_neg(tp_live_delay(), dl, sizeof dl);
        snprintf(tm, sizeof tm, T("Ir al vivo  %s"), dl);
        int pw = gfx_text_w(&font_small, tm) + 26, hov = ui_hover(tx, cy - 10, pw, 20);
        gfx_rrect(tx, cy - 10, pw, 20, 10, hov ? C_ACCENT : 0x1A1C20, 255);
        gfx_rframe(tx, cy - 10, pw, 20, 10, 1, C_ACCENT, 255);
        gfx_circle(tx + 10, cy, 4, hov ? C_DARK : 0x8A8D93, 255);
        gfx_text(&font_small, tx + 18, cy - font_small.line_h / 2, tm, hov ? C_DARK : C_TEXT);
        if (ui_click(tx, cy - 10, pw, 20)) kctl_act = KA_LIVE;
        tx += pw + 12;
    } else {
        long up = live_uptime(pinfo.start);
        if (up >= 0) fmt_hms(up, tm, sizeof tm); else snprintf(tm, sizeof tm, "%s", T("EN VIVO"));
        gfx_circle(tx + 5, cy, 5, tp_state() == TP_PLAYING ? C_ACCENT : C_WARN, 255);
        text_bold(&font_bold, tx + 16, y + 3, tm, C_TEXT);
        tx += 16 + gfx_text_w(&font_bold, tm) + 16;
    }
    if (tp_state() == TP_ERROR) snprintf(st, sizeof(st), T("Se cort\xc3\xb3: %s"), tp_error());
    else snprintf(st, sizeof(st), T("%s \xc2\xb7 %s \xc2\xb7 %.0f fps"), tp_status(), k_server[0] ? pm_name(k_play_mode) : tp_mode_text(), tp_fps());
    int right = SCR_W - 12;
    if (!media && !watch_details) { watch_buttons(right, cy); right -= 190; }   /* con el chat, los botones estan en el panel */
    if (right - tx > 40) gfx_text_fit(&font_small, tx, y + 5, st, C_DIM, right - tx - 8);
    /* barra: en clip/VOD se toca o arrastra para ir a ese punto */
    if (media && dur > 0) {
        int bx = 12, bwid = SCR_W - 24, hov = ui_hover(0, y + 21, SCR_W, 11);
        ui_hrec_track();   /* v1.8.2: la burbuja con el tiempo sigue al puntero mientras esta sobre la barra */
        if (hov && (UI.down & WPAD_BUTTON_A) && !UI.consumed) { kseek_drag = 1; UI.consumed = 1; }
        if (kseek_drag) {
            if (in_ptr.valid) { kdrag_frac = (in_ptr.x - bx) / (double)bwid; if (kdrag_frac < 0) kdrag_frac = 0; if (kdrag_frac > 1) kdrag_frac = 1; }
            if (!(in_ptr.held & WPAD_BUTTON_A)) { kseek_drag = 0; kctl_act = KA_SEEK; kctl_val = kdrag_frac * dur; }
        }
        double fr = kseek_drag ? kdrag_frac : frac;
        int th = hov || kseek_drag ? 7 : 5, fx = bx + (int)(bwid * fr);
        gfx_rrect(bx, y + 26, bwid, th, th / 2, 0x2A2D33, 255);
        gfx_rrect(bx, y + 26, fx - bx < 6 ? 6 : fx - bx, th, th / 2, C_ACCENT, 255);
        if (hov || kseek_drag) {
            gfx_circle(fx, y + 26 + th / 2, 7, 0xFFFFFF, 255);
            if (kseek_drag || hov) {
                char t[24]; double at = kseek_drag ? kdrag_frac * dur : (in_ptr.x - bx) / (double)bwid * dur;
                if (at < 0) at = 0; if (at > dur) at = dur;
                fmt_hms((long)at, t, sizeof t);
                int px = kseek_drag ? fx : in_ptr.x, tw = gfx_text_w(&font_small, t) + 10, tx2 = px - tw / 2;
                if (tx2 < 2) tx2 = 2; if (tx2 + tw > SCR_W - 2) tx2 = SCR_W - 2 - tw;
                /* r6: la burbuja va arriba de la banda (antes en y+2, encima del texto de estado "Reproduciendo VOD...") */
                int by = y - 22;
                gfx_video_mask_rect(tx2, by, tw, 18);   /* sobre el video: que el video no la tape */
                gfx_rrect(tx2, by, tw, 18, 4, 0x000000, 235); gfx_rframe(tx2, by, tw, 18, 4, 1, C_ACCENT, 255); gfx_text(&font_small, tx2 + 5, by + 1, t, C_TEXT);
            }
        }
    } else {
        gfx_rrect(12, y + 26, SCR_W - 24, 5, 2, 0x2A2D33, 255);
        int bw = (int)((SCR_W - 24) * frac); if (bw < 6) bw = 6;
        gfx_rrect(12, y + 26, bw, 5, 2, media ? C_ACCENT : (paused || tp_live_delay() >= 2 ? 0x5A5D63 : C_ACCENT), 255);
    }
    if (media) {
        const char *hb[] = { "A", T("Mostrar/ocultar"), "B", T("Volver"), "\x01", paused ? T("Reanudar") : T("Pausa"), "1", T("-10 s"), "2", T("+10 s"), "<>", T("Volumen") };
        static const u32 ac[] = { WPAD_BUTTON_A, WPAD_BUTTON_B, WPAD_BUTTON_UP, WPAD_BUTTON_1, WPAD_BUTTON_2, 0 };
        band_hints(hb, ac, 6);
    } else if (watch_details) {
        const char *hb[] = { "B", T("Canal"), "+", T("Completa"), "\x01", paused ? T("Reanudar") : T("Pausa"), "\x02", T("Vivo"), "1", T("Escribir"), "-", T("Seguir"), "2", T("Suscribir"), "<>", T("Volumen") };
        static const u32 ac[] = { WPAD_BUTTON_B, WPAD_BUTTON_PLUS, WPAD_BUTTON_UP, WPAD_BUTTON_DOWN, WPAD_BUTTON_1, WPAD_BUTTON_MINUS, WPAD_BUTTON_2, 0 };
        band_hints(hb, ac, 8);
    } else {
        const char *hb[] = { "A", T("Ocultar"), "B", T("Canal"), "\x01", paused ? T("Reanudar") : T("Pausa"), "\x02", T("Vivo"), "+", T("Chat"), "1", T("Escribir"), "-", T("Seguir"), "2", T("Suscribir") };
        static const u32 ac[] = { WPAD_BUTTON_A, WPAD_BUTTON_B, WPAD_BUTTON_UP, WPAD_BUTTON_DOWN, WPAD_BUTTON_PLUS, WPAD_BUTTON_1, WPAD_BUTTON_MINUS, WPAD_BUTTON_2 };
        band_hints(hb, ac, 8);
    }
    if (k_last_mock && k_server_ok) gfx_text(&font_small, SCR_W - 60, y + 5, T("DEMO"), C_WARN);
}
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
    /* interfaz nueva: con el puntero, A vota solo sobre la columna del chat (si no, es un clic en la banda) */
    if ((*d & WPAD_BUTTON_A) && (!in_ptr.valid || (in_ptr.x >= CHAT_X && in_ptr.y < SCR_H - BAND_H && !pts_btn_hit(in_ptr.x, in_ptr.y)))) {   /* v1.8: A sobre el boton de la recompensa no vota */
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
/* v1.8: puntos del canal (Cuenta TV). Pastilla con el saldo y boton "Reclamar recompensa" (puntero o A sin puntero; nunca solo). */
static void pts_icon(int cx, int cy, int r, u32 bg) {
    gfx_circle(cx, cy, r, C_ACCENT, 255);
    gfx_circle(cx, cy, r - 2, bg, 255);
    gfx_circle(cx, cy, r / 3 > 1 ? r / 3 : 1, C_ACCENT, 255);
}
static void pts_text(char *v, int sz) { long b = points_balance(); fmt_k(b > 2000000000L ? 2000000000 : (int)(b < 0 ? 0 : b), v, sz); }
static int pts_pill_w(void) { char v[24]; pts_text(v, sizeof(v)); return gfx_text_w(&font_small, v) + 30; }
static int pts_pill(int x, int y, int h, u32 bg) {   /* x = borde izquierdo; devuelve el ancho */
    char v[24]; pts_text(v, sizeof(v));
    int w = gfx_text_w(&font_small, v) + 30;
    u32 pb = gfx_mix(bg, 0xFFFFFF, 30);
    gfx_rrect(x, y, w, h, h / 2, pb, 255);
    pts_icon(x + 12, y + h / 2, 6, pb);
    gfx_text(&font_small, x + 23, y + (h - font_small.line_h) / 2, v, C_TEXT);
    return w;
}
static int pts_show_claim(void) { return points_claimable() || points_claiming(); }
static const char *pts_claim_label(void) { return points_claiming() ? T("Reclamando...") : T("Reclamar recompensa"); }
static int pts_glyph_w(void) { return 18 + 6; }
static int pts_claim_w(void) { return gfx_text_w(&font_small, pts_claim_label()) + 30 + (in_ptr.valid ? 0 : pts_glyph_w()); }
static void pts_claim_btn(int x, int y, int w, int h) {
    int busy = points_claiming(), hov = !busy && ui_hover(x, y, w, h);
    const char *l = pts_claim_label();
    int glyph = !in_ptr.valid && !busy, tw = gfx_text_w(&font_small, l), cw = tw + 18 + (glyph ? pts_glyph_w() : 0);
    int cx = x + (w - cw) / 2; if (cx < x + 6) cx = x + 6;
    u32 bg = busy ? 0x3A3A40 : (hov ? C_ACCENT2 : C_ACCENT), fg = busy ? C_DIM : C_DARK;
    gfx_rrect(x, y, w, h, h / 2 > 8 ? 8 : h / 2, bg, 255);
    if (glyph) {   /* sin puntero: A reclama */
        gfx_circle(cx + 9, y + h / 2, 9, C_DARK, 255);
        text_bold(&font_small, cx + 9 - gfx_text_w(&font_small, "A") / 2, y + (h - font_small.line_h) / 2, "A", C_ACCENT);
        cx += pts_glyph_w();
    }
    pts_icon(cx + 6, y + h / 2, 6, bg);
    gfx_text_fit(&font_small, cx + 18, y + (h - font_small.line_h) / 2, l, fg, x + w - cx - 22);
    gfx_text_fit(&font_small, cx + 19, y + (h - font_small.line_h) / 2, l, fg, x + w - cx - 23);
    if (ui_click(x, y, w, h) && !busy) points_claim();   /* ocupado: el clic igual se consume (si no, alternaba la barra) */
    pts_bx = x; pts_by = y; pts_bw = w; pts_bh = h;
}
/* pantalla completa (con la barra a la vista): arriba a la derecha, solo si entra sin pisar la tarjeta del canal */
static void draw_points_fs(void) {
    if (watching_media()) return;
    int vis = points_visible(), cl = pts_show_claim();
    if (!vis && !cl) return;
    int xr = SCR_W - 10, y = 8, h = 24, pw = vis ? pts_pill_w() : 0, cw = cl ? pts_claim_w() : 0, left = info_card_r + 12;
    if (vis && xr - pw >= left) { pts_pill(xr - pw, y, h, 0x000000); gfx_video_mask_rect(xr - pw, y, pw, h); }
    else pw = 0;
    if (cl) {
        int bx = pw ? xr - pw - 8 - cw : xr - cw, by = y;
        if (bx < left) { bx = xr - cw; by = y + h + 6; }   /* no entra en la fila: debajo del saldo */
        if (bx >= left) { pts_claim_btn(bx, by, cw, h); gfx_video_mask_rect(bx, by, cw, h); }
    }
}
static const Font *chat_font_ptr(void) {
    if (k_chat_font == 2) return &font_bold;
    if (k_chat_font == 1) return &font_body;
    return &font_small;
}
static void draw_chat_panel(void) {
    const Font *cf = chat_font_ptr();
    int clh = cf->line_h + (k_chat_font == 2 ? 2 : 0);
    static tchat_t msgs[24] KW_MEM2_BSS("chat_draw");   /* ~41 KB: en MEM2 */
    int n = chat_get(msgs, 24), i, k;
    int bot = SCR_H - BAND_H;
    chat_anim_begin();   /* la lista de emotes animados se arma de nuevo */
    /* "superposicion": la miniatura del directo oscurecida detras del chat (el video no pasa por aca) */
    {
        const kimg_t *im = thumb_get(pinfo.thumb);
        int vh = gfx_widescreen() ? SCR_H : 360, vy = (SCR_H - vh) / 2;
        int sx0, sy0, sx1, sy1; gfx_get_clip(&sx0, &sy0, &sx1, &sy1);   /* v1.8.2: se puede dibujar solo esta columna */
        gfx_clip(CHAT_X, 0, CHAT_W, bot);
        gfx_rect(CHAT_X, 0, CHAT_W, bot, 0x000000);
        if (im) gfx_blit_scaled(im->px, im->w, im->h, 0, vy, SCR_W, vh);
        gfx_rect_a(CHAT_X, 0, CHAT_W, bot, 0x000000, 200);
        gfx_hgrad_a(CHAT_X, 0, 18, bot, 0x000000, 120, 0);
        gfx_clip(sx0, sy0, sx1 - sx0, sy1 - sy0);
    }
    gfx_video_mask_rect(CHAT_X, 0, CHAT_W, SCR_H);
    text_bold(&font_title, SCR_W - 12 - gfx_text_w(&font_title, "KickWii") - 1, 6, "KickWii", C_ACCENT);
    if (!watching_vod && points_visible() && CHAT_X + 12 + pts_pill_w() + 10 < SCR_W - 12 - gfx_text_w(&font_title, "KickWii"))
        pts_pill(CHAT_X + 12, 8, 24, 0x000000);   /* v1.8: saldo de puntos del canal, a la izquierda del logo */
    int lim = watching_vod ? 0 : draw_poll_overlay();   /* v1.6: en un VOD no hay encuesta en vivo (la del directo ya cerrado) */
    if (lim < 40) lim = 40;
    pts_bw = 0;
    if (!watching_vod && pts_show_claim()) {   /* v1.8: recompensa diaria lista: boton manual debajo de la encuesta */
        pts_claim_btn(CHAT_X + 8, lim + 2, CHAT_W - 16, 26);
        lim += 32;
    }
    { int real = 0; for (i = 0; i < n; i++) if (!msgs[i].sys) real++;
      if (!real || !chat_connected()) {
        const char *st = chat_status()[0] ? chat_status() : T("Esperando mensajes...");
        char **ln; int nn = ui_wrap(&font_small, st, CHAT_W - 20, &ln);
        int sh = 6 + (nn > 0 ? nn : 1) * 16, i2;
        gfx_rrect(CHAT_X + 4, lim, CHAT_W - 8, sh, 4, C_PANEL, 230);
        gfx_rect(CHAT_X + 4, lim, 3, sh, C_WARN);
        for (i2 = 0; i2 < nn; i2++) { gfx_text(&font_small, CHAT_X + 12, lim + 3 + i2 * 16, ln[i2], C_TEXT); free(ln[i2]); }
        free(ln);
        lim += sh + 2;
      }
    }
    int y = bot - 44;   /* el chat baja hasta los botones redondos */
    const char *me = auth_ready() ? auth_login() : "";
    char at_me[72]; snprintf(at_me, sizeof(at_me), "@%s", me);
    for (i = n - 1; i >= 0 && y > lim; i--) {
        char buf[TC_TEXT + 40];   /* nombre (27) + ": " + texto (hasta TC_TEXT-1) */
        int nl_name = strlen(msgs[i].name);
        int rich = !msgs[i].sys && msgs[i].ne;
        if (msgs[i].sys) snprintf(buf, sizeof(buf), "%s", msgs[i].text);
        else snprintf(buf, sizeof(buf), "%s: %s", msgs[i].name, msgs[i].text);
        char **ln = NULL; int nl = 0, hgt;
        if (rich) hgt = chat_rich(cf, CHAT_X + 10, 0, CHAT_W - 20, &msgs[i], msgs[i].color, C_TEXT, 0) + 5;
        else { nl = ui_wrap(cf, buf, CHAT_W - 20, &ln); hgt = nl * clh + 5; }
        if (y - hgt < lim) { for (k = 0; k < nl; k++) free(ln[k]); free(ln); break; }
        y -= hgt;
        int mine = me[0] && !msgs[i].sys && !strcasecmp(msgs[i].name, me);
        int ment = me[0] && !msgs[i].sys && !mine && strcasestr(msgs[i].text, at_me);
        if (mine || ment) {
            gfx_rect(CHAT_X + 4, y - 1, CHAT_W - 8, hgt - 1, mine ? 0x173A12 : 0x3A2C0E);
            gfx_rect(CHAT_X + 4, y - 1, 3, hgt - 1, mine ? C_ACCENT : C_WARN);
        }
        if (rich) { chat_rich(cf, CHAT_X + 10, y, CHAT_W - 20, &msgs[i], msgs[i].color, C_TEXT, 1); continue; }
        for (k = 0; k < nl; k++) {
            int yy = y + k * clh;
            if (msgs[i].sys) gfx_text(cf, CHAT_X + 10, yy, ln[k], msgs[i].color ? msgs[i].color : C_FAINT);
            else if (k == 0 && nl_name && !strncmp(ln[k], msgs[i].name, nl_name)) {
                text_bold(cf, CHAT_X + 10, yy, msgs[i].name, msgs[i].color);
                gfx_text(cf, CHAT_X + 11 + gfx_text_w(cf, msgs[i].name), yy, ln[k] + nl_name, C_TEXT);
            } else gfx_text(cf, CHAT_X + 10, yy, ln[k], C_TEXT);
        }
        for (k = 0; k < nl; k++) free(ln[k]);
        free(ln);
    }
    /* el chat se escribe con 1 / Escribir; no hay herramientas de moderacion */
    watch_buttons(SCR_W - 12, bot - 22);
}
static int fs_osd_was = -1,fs_details_was=-1,last_chat_gen=-1;
static u64 fs_last_osd = 0, fs_last_full = 0, fs_last_comp = 0;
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
/* interfaz nueva: indicador "Cargando / Buscando..." centrado sobre el video (el video no se dibuja debajo) */
static void draw_wait_pill(int chatm) {
    const char *st = tp_status();
    /* ya reproduciendo pero sin el primer cuadro nuevo (p. ej. descartando hasta el punto buscado): no decir "Reproduciendo" */
    if (tp_state() == TP_PLAYING && !strstr(st, "...")) st = T("Cargando...");
    int cx = chatm ? CHAT_X / 2 : SCR_W / 2, w = gfx_text_w(&font_bold, st) + 76, h = 52, x = cx - w / 2, y = SCR_H / 2 - h / 2 - 10;
    if (w < 200) { w = 200; x = cx - w / 2; }
    gfx_rrect(x, y, w, h, 14, 0x000000, 215);
    gfx_rframe(x, y, w, h, 14, 1, 0x2A2D33, 255);
    gfx_video_mask_rect(x, y, w, h);
    ui_spinner(x + 30, y + h / 2, 13);
    text_bold(&font_bold, x + 54, y + (h - font_bold.line_h) / 2, st, C_TEXT);
}
/* v1.6: el puntero sobre el video ya no repinta toda la interfaz en cada movimiento: es una capa aparte (se guarda lo
 * que hay debajo en cptr_under, se dibuja la flecha en el lienzo y solo se reconvierten los dos rectangulos chicos).
 *
 * v1.8.2 (cortes, tirones y bajones de FPS al mover el puntero sobre un directo o VOD):
 *   - antes la capa aparte solo valia con el puntero sobre el video. Sobre la banda de controles, la columna del chat o
 *     la tarjeta del canal, CADA movimiento repintaba toda la interfaz (lienzo entero, textos, esquinas redondeadas,
 *     degradados) y la reconvertia entera a YUYV, hasta 60 veces por segundo, en el hilo principal (prioridad 64, por
 *     encima del video 56, el demux/audio 54 y la red 50): el H.264 se quedaba sin CPU (bajones de FPS), el bucle
 *     tardaba mas que un cuadro (tirones) y el audio y la red se vaciaban (cortes). Ahora el puntero se mueve solo en
 *     toda la pantalla; mientras se dibuja se anotan las zonas de resalte (ui_hover) y solo si el puntero entra o sale
 *     de una se repinta: la banda o el chat solos si el resalte vive ahi, todo solo si hay un globo que sale afuera.
 *   - con los controles a la vista (y cada movimiento del puntero los mantiene) se repintaba TODO cada 250 ms. Ahora se
 *     redibuja solo la banda, y solo si cambio algo de lo que muestra (tiempo, fps, estado, volumen...); la tarjeta del
 *     canal solo si cambian sus datos; el chat solo su columna. Los avisos (toast) siguen repintando todo.
 *   - el puntero se ponia encima del video DESPUES de VIDEO_WaitVSync, en el XFB que ya se estaba mostrando, con otra
 *     limpieza de cache de todo el XFB: ahora va en el mismo gfx_composite, antes de mostrar (gfx_set_overlay).
 *   - la flecha se dibuja desde un sprite cacheado (ui_draw_cursor_at), no rasterizando triangulos en cada cuadro.
 *   - entrar/salir el IR de la pantalla y mantener A apretado ya no repintan todo (solo el puntero / los flancos). */
#define CPTR_W 26
#define CPTR_H 34
static u32 cptr_under[CPTR_W * CPTR_H];
static int cptr_ok = 0, cptr_x = 0, cptr_y = 0;
static void cptr_draw(void) {   /* guarda el fondo y dibuja la flecha en el lienzo, en la posicion del puntero */
    cptr_x = in_ptr.x; cptr_y = in_ptr.y; cptr_ok = 1;
    gfx_noclip();
    gfx_canvas_save(cptr_x - 2, cptr_y - 2, CPTR_W, CPTR_H, cptr_under);
    ui_draw_cursor_at(cptr_x, cptr_y);
}
static void cptr_hide(void) { if (cptr_ok) gfx_canvas_restore(cptr_x - 2, cptr_y - 2, CPTR_W, CPTR_H, cptr_under); }
static void cptr_redraw(void) {   /* despues de cptr_hide y de dibujar debajo: la flecha otra vez en el mismo lugar */
    if (!cptr_ok) return;
    gfx_noclip();
    gfx_canvas_save(cptr_x - 2, cptr_y - 2, CPTR_W, CPTR_H, cptr_under);
    ui_draw_cursor_at(cptr_x, cptr_y);
}
static void cptr_mark(int x, int y) { gfx_ui_mark_rect(x - 2, y - 2, x - 2 + CPTR_W, y - 2 + CPTR_H); }
/* redibuja solo una zona del lienzo (banda o columna del chat) y reconvierte solo esa zona; sin clics */
static void zone_refresh(int x0, int y0, int x1, int y1, int tag, void (*fn)(void)) {
    u32 sd = UI.down; int sc = UI.consumed;
    UI.down = 0; UI.consumed = 1;
    cptr_hide();
    ui_hrec_start(tag);
    gfx_clip(x0, y0, x1 - x0, y1 - y0);
    fn();
    gfx_noclip();
    ui_hrec_stop();
    cptr_redraw();
    gfx_ui_mark_rect(x0, y0, x1, y1);
    if (cptr_ok) cptr_mark(cptr_x, cptr_y);
    gfx_ui_commit_rows();
    UI.down = sd; UI.consumed = sc;
}
/* burbuja de la barra (clip/VOD, pantalla completa): la franja de arriba de la banda es video (lienzo negro); se limpia,
   se vuelven los huecos del video a como estaban antes de la banda y se dibuja la banda con la burbuja nueva */
static void draw_band_seek(void) {
    gfx_video_mask_restore();
    gfx_rect(0, SCR_H - BAND_H - 24, SCR_W, 24, 0x000000);
    draw_band();
}
static unsigned sig_s(unsigned h, const char *s) { if (s) for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u; return (h ^ 0xFFu) * 16777619u; }
static unsigned sig_i(unsigned h, long v) { return (h ^ (unsigned)v ^ (unsigned)(v >> 16)) * 16777619u; }
/* lo que muestra la banda (si cambia, se redibuja solo la banda) */
static unsigned band_sig(void) {
    unsigned h = 2166136261u;
    int media = watching_media();
    if (media) {
        double dur = tp_duration() > 0 ? tp_duration() : (watching_vod ? cur_vod.duration : cur_clip.duration);
        double pos = kseek_drag ? kdrag_frac * dur : tp_position(), fr;
        if (pos < 0) pos = 0;
        fr = dur > 0 ? pos / dur : 0; if (fr > 1) fr = 1;
        h = sig_i(h, (long)pos); h = sig_i(h, (long)dur); h = sig_i(h, (long)((SCR_W - 24) * fr));
    } else {
        double ld = tp_live_delay();
        if (tp_paused() || ld >= 2) h = sig_i(h, 1000000L + (long)(ld + 0.5));
        else h = sig_i(h, live_uptime(pinfo.start));
    }
    h = sig_i(h, media); h = sig_i(h, tp_paused()); h = sig_i(h, tp_state()); h = sig_i(h, tp_volume());
    h = sig_i(h, kseek_drag); h = sig_i(h, kvol_drag); h = sig_i(h, (long)(tp_fps() + 0.5));
    h = sig_s(h, tp_status()); h = sig_s(h, k_server[0] ? pm_name(k_play_mode) : tp_mode_text());
    if (tp_state() == TP_ERROR) { h = sig_s(h, tp_error()); h = sig_i(h, recon_active * 16 + recon_tries); }
    h = sig_i(h, k_last_mock && k_server_ok);
    return h;
}
/* tarjeta / tira del canal, chip de calidad y botones (si cambia, se repinta todo) */
static unsigned info_sig(void) {
    const kstream_t *c = &pinfo;
    unsigned h = 2166136261u;
    h = sig_s(h, c->name); h = sig_s(h, c->title); h = sig_s(h, c->cat); h = sig_s(h, c->lang);
    h = sig_i(h, c->viewers); h = sig_i(h, c->verified);
    h = sig_i(h, (long)(unsigned long)thumb_get(c->avatar));
    h = sig_i(h, tp_state() == TP_PLAYING); h = sig_i(h, watching_media()); h = sig_i(h, watching_vod); h = sig_i(h, watch_details);
    h = sig_i(h, (curpic && tp_has_video()) ? curpic->h : (tp_state() == TP_PLAYING ? -1 : -2));
    h = sig_i(h, social_favorite(pinfo.slug));
    return h;
}
static int watch_frame(int input, int pmoved) {
    const tv_pic_t *pic = curpic;
    static int ptr_dirty = 0;
    static unsigned band_was = 0, info_was = 0, toast_was = 0;
    static u64 band_t = 0, chat_t = 0, seek_t = 0;
    static int full_pending = 0, seek_pending = 0;
    int has = pic && tp_has_video();
    int wait = has && tp_waiting();
    static int wait_was = 0;
    (void)pmoved;
    if (wait != wait_was) { wait_was = wait; input = 1; dlog("player: indicador de carga %s", wait ? "visible" : "oculto (primer cuadro nuevo)"); }
    if (fs_details_was != watch_details) { fs_details_was = watch_details; fs_last_pic = NULL; fs_last_osd = 0; fs_osd_was = -1; input = 1; }
    int chatm = watch_details && chat_col_ok();
    int osd = chatm || ticks_to_millisecs(gettime() - osd_t) < 5000 || tp_state() != TP_PLAYING || tp_paused();   /* en pausa los controles quedan a la vista */
    u64 now = gettime();
    int ms = ticks_to_millisecs(now - fs_last_osd), g = chat_gen() + poll_gen() * 7919;
    int bot = SCR_H - BAND_H;
    /* puntero: se ve (pv) y se movio / aparecio / desaparecio respecto de donde esta dibujado */
    int pv = osd && in_ptr.valid;
    int hx0 = 0, hy0 = 0, hx1 = 0, hy1 = 0, hc = 0, pchg = 0;
    if (pv != cptr_ok) pchg = 1;
    else if (pv && (in_ptr.x != cptr_x || in_ptr.y != cptr_y)) {
        hc = ui_hrec_changed(cptr_ok, cptr_x, cptr_y, pv, in_ptr.x, in_ptr.y, &hx0, &hy0, &hx1, &hy1);
        pchg = hc || abs(in_ptr.x - cptr_x) + abs(in_ptr.y - cptr_y) >= 2;   /* temblor de 1 px del IR: no redibujar */
    }
    if (pchg && pv != cptr_ok) hc = ui_hrec_changed(cptr_ok, cptr_x, cptr_y, pv, in_ptr.x, in_ptr.y, &hx0, &hy0, &hx1, &hy1);
    int fastptr = 0, zband = 0, zchat = 0, zseek = 0, dirty;
    unsigned tsv = ui_toast_sig();   /* con un aviso en pantalla (se dibuja encima de todo) no se redibujan zonas sueltas */
    if (pchg && !input) {
        if (!osd || osd != fs_osd_was || hc >= 4) input = 1;                /* controles apareciendo */
        else if (hc == 3) {                                                 /* burbuja de la barra de clip/VOD */
            fastptr = 1;
            if (has && !chatm && !wait && !tsv) seek_pending = 1;           /* solo banda + franja de la burbuja */
            else full_pending = 1;                                          /* con el chat: todo, a lo sumo ~15 por segundo */
        }
        else if (!hc) fastptr = 1;                                          /* ningun resalte cambia: solo el puntero */
        else if (has && !tsv && hy0 >= bot) { fastptr = 1; zband = 1; }     /* resalte dentro de la banda */
        else if (has && !tsv && chatm && hx0 >= CHAT_X && hy1 <= bot) { fastptr = 1; zchat = 1; }   /* resalte dentro del chat */
        else input = 1;                                                     /* globos que salen de su zona: todo */
    }
    if (!has) dirty = input || ms >= 33 || osd != fs_osd_was;
    else dirty = input || osd != fs_osd_was;
    if (wait && ms >= 80) dirty = 1;   /* el spinner gira */
    if (full_pending && ms >= 66) dirty = 1;
    if (!dirty && seek_pending && ticks_to_millisecs(now - seek_t) >= 33) {
        if (has && osd && osd == fs_osd_was && !chatm && !wait && !tsv) zseek = 1; else dirty = 1;
    }
    if (!dirty && has && osd) {
        if (tsv != toast_was) { if (ms >= 100) dirty = 1; }                 /* aviso que aparece, se desvanece o se va */
        else if (ticks_to_millisecs(now - band_t) >= 250) {
            band_t = now;
            if (info_sig() != info_was) dirty = 1;
            else if (band_sig() != band_was) { if (tsv) dirty = 1; else zband = 1; }
        }
        if (!dirty && chatm) {
            int cms = ticks_to_millisecs(now - chat_t);
            if ((g != last_chat_gen && cms >= 250) || cms >= 1000) { if (tsv) dirty = 1; else zchat = 1; }
        }
    }
    if (dirty) {
        gfx_clear(0x000000);
        gfx_video_mask_clear();
        ui_hrec_start(-1);
        if (!has) {
            const kimg_t *th = thumb_get(pinfo.thumb);
            int vh = gfx_widescreen() ? SCR_H : 360, vy = (SCR_H - vh) / 2, cx = chatm ? CHAT_X / 2 : SCR_W / 2;
            if (th) { gfx_blit_scaled(th->px, th->w, th->h, 0, vy, SCR_W, vh); gfx_rect_a(0, vy, SCR_W, vh, 0, 150); }
            if (tp_state() == TP_PLAYING && !tp_has_video() && !tp_waiting()) { gfx_text_c(&font_bold, cx, 230, T("Solo audio"), C_DIM); draw_vu(cx - 120, 260, 240, 14); }
            else if (tp_state() != TP_ERROR) { if (tp_paused()) { gfx_icon(IC_PAUSE, cx, 230, 30, C_DIM); gfx_text_c(&font_small, cx, 262, tp_status(), C_DIM); }
                else if (tp_state() == TP_ENDED) { gfx_icon(IC_PLAY, cx, 230, 30, C_DIM); text_bold(&font_bold, cx - gfx_text_w(&font_bold, tp_status()) / 2, 256, tp_status(), C_TEXT); }   /* fin: sin spinner */
                else draw_wait_pill(chatm); }   /* interfaz nueva: indicador bien visible aunque no haya miniatura */
            else if (recon_active && recon_tries > 0) {
                char rmsg[128];
                snprintf(rmsg, sizeof(rmsg), T("Reconectando... (%d/%d) - B: cancelar"), recon_tries, RECON_MAX);
                gfx_rrect(cx - 190, 224, 380, 38, 8, C_PANEL, 235);
                gfx_text_c(&font_bold, cx, 234, rmsg, C_ACCENT);
            } else gfx_text_c(&font_small, cx, 240, tp_error(), C_TEXT);
        }
        if (!chatm) pts_bw = 0;   /* v1.8: el boton de la columna del chat ya no esta */
        if (osd) { if (chatm) draw_info_strip(); else { draw_info_card(); draw_points_fs(); } }
        if (chatm) { ui_hrec_tag(2); draw_chat_panel(); last_chat_gen = g; chat_t = now; }
        gfx_video_mask_snapshot();
        if (osd) { ui_hrec_tag(1); draw_band(); }
        ui_hrec_tag(0);
        if (wait) draw_wait_pill(chatm);
        ui_draw_toast(SCR_H);
        ui_hrec_stop();
        cptr_ok = 0;
        if (osd && in_ptr.valid) cptr_draw();   /* puntero del reproductor (mismo de siempre, verde Kick) */
        gfx_ui_cache_rows(0, SCR_H);
        fs_last_osd = now;
        ptr_dirty = 0;
        toast_was = ui_toast_sig(); band_t = now;
        full_pending = seek_pending = 0;
        if (has && osd) { info_was = info_sig(); band_was = band_sig(); }
    } else {
        if (fastptr) {
            int ox = cptr_x, oy = cptr_y, had = cptr_ok;
            cptr_hide(); cptr_ok = 0;
            if (pv) cptr_draw();
            if (had) cptr_mark(ox, oy);
            if (cptr_ok) cptr_mark(cptr_x, cptr_y);
            gfx_ui_commit_rows();
            ptr_dirty = 1;
        }
        if (zchat) { zone_refresh(CHAT_X, 0, SCR_W, bot, 2, draw_chat_panel); last_chat_gen = g; chat_t = now; ptr_dirty = 1; }
        if (zseek) { zone_refresh(0, bot - 24, SCR_W, SCR_H, 1, draw_band_seek); seek_pending = 0; seek_t = now; zband = 0; band_was = band_sig(); band_t = now; ptr_dirty = 1; }
        if (zband) { zone_refresh(0, bot, SCR_W, SCR_H, 1, draw_band); band_was = band_sig(); band_t = now; ptr_dirty = 1; }
    }
    fs_osd_was = osd;
    int anim = 0;
    if (chatm) {
        anim_strain_update();
        if (!dirty && chat_anim_due()) {
            /* el emote animado se dibuja entero (con su fondo): si el puntero lo pisa, sacarlo antes y ponerlo despues */
            int over = cptr_ok && cptr_x - 2 + CPTR_W > CHAT_X;
            if (over) cptr_hide();
            anim = chat_anim_tick() > 0;
            if (over) { cptr_redraw(); cptr_mark(cptr_x, cptr_y); gfx_ui_commit_rows(); anim = 1; }
        }
    }
    else chat_anim_reset();
    int newpic = has && (pic != fs_last_pic || pic->pts != fs_last_pts);
    if (!newpic && !dirty && !anim && !(ptr_dirty && ticks_to_millisecs(now - fs_last_comp) >= 30)) return 0;   /* el puntero sin cuadro nuevo se muestra como mucho a ~30 por segundo */
    ptr_dirty = 0; fs_last_comp = now;
    if (has) { fs_last_pic = pic; fs_last_pts = pic->pts; }
    /* el video tapa el lienzo: el puntero se vuelve a poner encima en el mismo XFB, antes de mostrarlo */
    if (osd && cptr_ok) gfx_set_overlay(cptr_x - 2, cptr_y - 2, CPTR_W, CPTR_H);
    if (!has) { memset(rowsrc, 2, sizeof(rowsrc)); gfx_composite(NULL, 0, 0, 0, 0, rowsrc); }
    else {
        if (osd) { memset(rowsrc, 1, SCR_H - BAND_H); memset(rowsrc + SCR_H - BAND_H, 2, BAND_H); }
        else if (wait) memset(rowsrc, 1, sizeof(rowsrc));   /* lienzo (con el indicador enmascarado) + video */
        else { memset(rowsrc, 0, sizeof(rowsrc)); gfx_video_mask_clear(); }
        gfx_composite(pic, 0, 0, SCR_W, SCR_H, rowsrc);
    }
    return 1;
}

/* ---------------------------------------------------------------- ajustes */
/* Help and About are translated paragraph by paragraph (i18n.c: tr_join). */
static const char *const help_parts[] = {
    "CONTROLES\n",
    "Puntero + A: elegir tarjeta, chip o bot\xc3\xb3n.  Cruceta: moverse por la grilla.\n",
    "1: buscar (teclado en pantalla).  2: actualizar.  -: cambiar idioma.  B: ajustes / volver.\n",
    "Viendo un directo: B vuelve al canal, Izq/Der volumen, A muestra la barra, + cambia pantalla completa/chat, -: seguir, 2: suscribirse.  HOME: men\xc3\xba HOME.\n",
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
    "Sin cuenta muestra lo mismo que kick.com sin iniciar sesi\xc3\xb3n. ",
    "Con el login opcional pod\xc3\xa9s escribir en el chat, y si vincul\xc3\xa1s tu cuenta la app usa los beneficios de tu cuenta (VODs para suscriptores). Los contenidos pertenecen a sus creadores.\n\n",
    "M\xc3\xbasica de la intro: \"Clair de lune\" (Suite bergamasque) de Claude Debussy, piano: Laurens Goedhart (2011), ",
    "dominio p\xc3\xba" "blico (Public Domain Mark), v\xc3\xad" "a Wikimedia Commons. Recortada a 45 s y comprimida.\n\n",
    "Software: FFmpeg/libavcodec/libavformat (LGPL 2.1), libcurl, mbedTLS, zlib, libogc, fuente DejaVu Sans, fuente Noto Sans CJK (subconjunto, SIL OFL 1.1). ",
    "Imagen de carga (intro y banner del canal): la eligi\xc3\xb3 el usuario (wordmark KICK pixelado sobre negro).",
    NULL };
static char help_buf[6144], about_buf[4096];
static const char *help_text(void) {
    /* v1.8.5: fuera del canal WAD no hay menu HOME: la ayuda dice "HOME: salir.", como antes */
    const char *parts[sizeof(help_parts) / sizeof(help_parts[0])];
    int i, n = (int)(sizeof(help_parts) / sizeof(help_parts[0]));
    for (i = 0; i < n; i++) {
        parts[i] = help_parts[i];
        if (parts[i] && !home_menu_enabled() && strstr(parts[i], "HOME: men\xc3\xba HOME."))
            parts[i] = "Viendo un directo: B vuelve al canal, Izq/Der volumen, A muestra la barra, + cambia pantalla completa/chat, -: seguir, 2: suscribirse.  HOME: salir.\n";
    }
    tr_join(help_buf, sizeof(help_buf), parts);
    return help_buf;
}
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


static const char *chat_font_choice(int m) {
    static const char *const c[] = { "Peque\xc3\xb1" "a", "Mediana", "Grande" };
    if (m < 0 || m > 2) m = 0;
    return T(c[m]);
}
static void chat_font_settings(void) {
    int choice = k_chat_font;
    char *items[3] = { (char *)chat_font_choice(0), (char *)chat_font_choice(1), (char *)chat_font_choice(2) };
    u32 r = sui_list(T("Tama\xc3\xb1o de letra del chat"), T("A: aplicar   B: volver"), items, 3, &choice);
    if (r == WPAD_BUTTON_HOME) { quit = 1; return; }
    if (r != WPAD_BUTTON_A) return;
    k_chat_font = choice;
    cfg_save();
}
static void open_recent_idx(int idx) {
    char slugs[15][48], names[15][64];
    int n = social_recents(slugs, names, 15);
    if (idx < 0 || idx >= n) return;
    for (int j = 0; j < live.n; j++) {
        if (!strcasecmp(live.v[j].slug, slugs[idx])) {
            kstream_t r = live.v[j];
            open_channel(&r, r.slug);
            return;
        }
    }
    open_channel(NULL, slugs[idx]);
}
static void recents_screen(void) {
    char slugs[15][48], names[15][64];
    int n = social_recents(slugs, names, 15);
    if (!n) {
        ui_toast(T("Todav\xc3\xada no viste ning\xc3\xban canal."));
        return;
    }
    char labels[16][128];
    char *items[16];
    for (int i = 0; i < n; i++) {
        int is_live = 0;
        for (int j = 0; j < live.n; j++) if (!strcasecmp(live.v[j].slug, slugs[i])) { is_live = 1; break; }
        if (is_live) snprintf(labels[i], 128, "%s\n%s · @%s", names[i], T("EN VIVO"), slugs[i]);
        else snprintf(labels[i], 128, "%s\n@%s", names[i], slugs[i]);
        items[i] = labels[i];
    }
    snprintf(labels[n], 128, "%s", T("Borrar historial"));
    items[n] = labels[n];
    int ch = 0;
    u32 r = sui_list(T("Recientes"), T("A: elegir   B: volver"), items, n + 1, &ch);
    if (r == WPAD_BUTTON_HOME) { quit = 1; return; }
    if (r != WPAD_BUTTON_A) return;
    if (ch == n) {
        if (sui_confirm(T("Recientes"), T("\xc2\xbfBorrar el historial de canales recientes?"))) {
            social_recents_clear();
            hrec = 0;
            ui_toast(T("Historial borrado."));
        }
        return;
    }
    open_recent_idx(ch);
}

static void settings(void) {
    int sel_i = 0;
    while (!quit) {
        char it[13][160];
        char *items[13];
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
        snprintf(it[11],160,"%s\n%s",T("Tama\xc3\xb1o de letra del chat"),chat_font_choice(k_chat_font));
        if (updater_found_ver()[0]) snprintf(it[12],160,"%s\n" "%s",T("Buscar actualizaciones"),updater_found_ver());
        else snprintf(it[12],160,"%s\nv%s",T("Buscar actualizaciones"),TV_VERSION);
        items[0]=it[10];
        items[1]=it[8];
        items[2]=it[11];
        items[3]=it[12];
        for (i=0;i<8;i++)items[i+4]=it[i];
        items[12]=it[9];
        u32 r = sui_list(T("Ajustes"), T("A: elegir   B: volver"), items, 13, &sel_i);
        if (r == WPAD_BUTTON_HOME) { quit = 1; return; }
        if (r != WPAD_BUTTON_A) return;
        switch (sel_i==0?10:sel_i==1?8:sel_i==2?11:sel_i==3?12:sel_i==12?9:sel_i-4) {
        case 11: chat_font_settings(); break;
        case 12: if (updater_screen()) { quit = 1; return; } break;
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

#ifdef KTV_DEMO
/* solo capturas de prueba en Dolphin (el puntero del mouse no es fiable alli): guion.txt en la SD con
   lineas "<segundos desde el arranque> <orden> [args]": ptr X Y | noptr | btn A|B|UP|DOWN|LEFT|RIGHT|1|2|PLUS|MINUS
   | press / release (A sostenido, para arrastrar) | canal SLUG | vivo (primer directo de Inicio) | vod K | clip K */
static struct { float t; char cmd[12]; char a[48]; int x, y; } dg[64];
static int ndg = 0, idg = 0; static u64 dg_t0 = 0;
static u32 demo_hold = 0;
static void demo_load(void) {
    FILE *f = fopen("sd:/apps/KickWii/guion.txt", "rb"); char l[128];
    if (!f) f = fopen("usb:/apps/KickWii/guion.txt", "rb");
#ifdef DEMO_GUION
    if (!f) f = fmemopen((void *)DEMO_GUION, strlen(DEMO_GUION), "r");   /* prueba sin SD ni USB: guion compilado (-include) */
#endif
    dg_t0 = gettime();
    if (!f) return;
    while (ndg < 64 && fgets(l, sizeof(l), f)) {
        dg[ndg].a[0] = 0; dg[ndg].x = dg[ndg].y = 0;
        int n = sscanf(l, "%f %11s %47s %d", &dg[ndg].t, dg[ndg].cmd, dg[ndg].a, &dg[ndg].y);
        if (n >= 2) { dg[ndg].x = atoi(dg[ndg].a); ndg++; }
    }
    fclose(f); dlog("guion: %d ordenes", ndg);
}
static int demo_ro = 0;
static u32 demo_tick(void) {
    u32 b = 0; double now = ticks_to_millisecs(gettime() - dg_t0) / 1000.0;
    while (idg < ndg && dg[idg].t <= now) {
        const char *c = dg[idg].cmd, *a = dg[idg].a;
        dlog("guion %.1f: %s %s %d", now, c, a, dg[idg].y);
        if (!strcmp(c, "ptr")) in_set_ptr(dg[idg].x, dg[idg].y, 1);
        else if (!strcmp(c, "noptr")) in_hide_ptr();
        else if (!strcmp(c, "sinir")) { extern u64 demo_noir_until; demo_noir_until = gettime() + secs_to_ticks(dg[idg].x > 0 ? dg[idg].x : 5); }
        else if (!strcmp(c, "press")) { demo_hold = WPAD_BUTTON_A; b |= WPAD_BUTTON_A; }
        else if (!strcmp(c, "release")) demo_hold = 0;
        else if (!strcmp(c, "btn")) b |= !strcmp(a, "A") ? WPAD_BUTTON_A : !strcmp(a, "B") ? WPAD_BUTTON_B : !strcmp(a, "UP") ? WPAD_BUTTON_UP :
            !strcmp(a, "DOWN") ? WPAD_BUTTON_DOWN : !strcmp(a, "LEFT") ? WPAD_BUTTON_LEFT : !strcmp(a, "RIGHT") ? WPAD_BUTTON_RIGHT :
            !strcmp(a, "1") ? WPAD_BUTTON_1 : !strcmp(a, "2") ? WPAD_BUTTON_2 : !strcmp(a, "PLUS") ? WPAD_BUTTON_PLUS : !strcmp(a, "MINUS") ? WPAD_BUTTON_MINUS : 0;
        else if (!strcmp(c, "canal")) { open_channel(NULL, a); if (chan.live > 0) start_watch(); }
        else if (!strcmp(c, "vivo")) { int k = atoi(a); if (k >= 0 && k < live.n) { kstream_t r = live.v[k]; open_channel(&r, r.slug); if (chan.live > 0) start_watch(); } }
        else if (!strcmp(c, "vod")) { int k = atoi(a); if (k >= 0 && k < vods.n) start_vod(k); else dlog("guion: sin VOD %d (n=%d)", k, vods.n); }
        else if (!strcmp(c, "inicio")) { screen = SCR_HOME; home_row = home_srow = 0; nav_focus = -1; }
        else if (!strcmp(c, "fav") && demo_ro) dlog("guion: fav %s ya guardado=%d (no se cambia)", a, social_favorite(a));
        else if (!strcmp(c, "fav")) { int ok = social_toggle_favorite(a); dlog("guion: fav %s -> %d, guardado=%d", a, ok, social_favorite(a)); fol_loaded = 0; }
        else if (!strcmp(c, "seguidos")) { screen = SCR_FOLLOW; nav_focus = -1; }
        /* prueba de guardado (NAND): "unavez" = solo en el primer arranque se cambian aspecto/idiomas/favorito */
        else if (!strcmp(c, "unavez")) { char b[8]; demo_ro = sh_cfg_read("prueba.txt", b, sizeof b); if (!demo_ro) sh_cfg_write("prueba.txt", "1"); }
        else if (demo_ro && (!strcmp(c, "aspecto") || !strcmp(c, "uilang") || !strcmp(c, "lang") || !strcmp(c, "fav"))) ;
        else if (!strcmp(c, "aspecto")) { gfx_set_aspect(dg[idg].x); cfg_save(); dlog("guion: aspecto %d", dg[idg].x); }
        else if (!strcmp(c, "uilang")) { i18n_set(dg[idg].x); ui_lang_explicit = 1; cfg_save(); thumbs_flush(); }
        else if (!strcmp(c, "lang")) next_language();
        else if (!strcmp(c, "acerca")) sui_text_view(T("Acerca de"), T("A/B: volver"), about_text());   /* captura de Acerca de */
        else if (!strcmp(c, "buscar")) {
            char err[220] = ""; snprintf(search_q, sizeof(search_q), "%s", a);
            klist_clear(&results); rsel = 0; rscroll = 0;
            int r = kw_search(search_q, &results, err, sizeof(err));
            snprintf(search_err, sizeof(search_err), "%s", r < 0 ? err : "");
            screen = SCR_SEARCH; dlog("guion: buscar '%s' r=%d n=%d", search_q, r, results.n);
        }
        else if (!strcmp(c, "clip")) { int k = atoi(a); load_clips(1); if (k >= 0 && k < clips.n) start_clip(k); else dlog("guion: sin clip %d (n=%d)", k, clips.n); }
        idg++;
    }
    if (demo_hold) in_ptr.held |= demo_hold;
    return b;
}
#endif
/* ---------------------------------------------------------------- principal */
/* abre una categoria del Inicio (la tira o la fila de categorias) como la de Explorar; sin id, filtra la fila */
static void open_home_category(int ci) {   /* ci: indice en cats[] */
    unsigned long id = catsid[ci] ? catsid[ci] : cat_id_by_name(cats[ci]);
    if (!id) { cat_sel = ci + 1; hcat = ci + 1; sel = 0; hsc_t[0] = 0; home_row = home_srow = 0; rebuild_filter(); return; }
    kc_category c; memset(&c, 0, sizeof c);
    c.id = id; snprintf(c.name, sizeof c.name, "%s", cats[ci]); snprintf(c.art, sizeof c.art, "%s", catsart[ci]);
    active_category = c; cat_sel = sel = scroll = scroll_t = 0; screen = SCR_LIVE; load_live(1);
}
static void load_strip(int k) {
    char err[220] = "", after[256] = ""; int more = 0, r;
    snprintf(hstrip_name[k], sizeof hstrip_name[k], "%s", cats[k]);
    klist_clear(&hstrip[k]);
    unsigned long id = catsid[k] ? catsid[k] : cat_id_by_name(cats[k]);
    hstrip_id[k] = id;
    if (!id) { hstrip_state[k] = 0; hstrip_next[k] = gettime() + secs_to_ticks(3); return; }   /* el catalogo todavia no llego: reintentar */
    ui_backdrop_suspend(1);
    sui_busy("KickWii", T("Cargando categor\xc3\xad" "a..."));
    BUSY(r = kw_category_live(id, after, sizeof after, &hstrip[k], &more, err, sizeof err));
    sui_busy_end();
    ui_backdrop_suspend(0);
    if (r < 0) { hstrip_state[k] = -1; hstrip_next[k] = 0; klist_clear(&hstrip[k]); LOG("tira %s: %s", cats[k], err); return; }
    {   /* sin los ocultos por el filtro; solo STRIP_N */
        klist_t *L = &hstrip[k]; int i, o = 0;
        for (i = 0; i < L->n; i++) {
            if (hidden_by_filter(&L->v[i])) continue;
            if (o != i) L->v[o] = L->v[i];
            snprintf(L->v[o].catart, sizeof L->v[o].catart, "%s", catsart[k]);
            o++;
        }
        L->n = o < STRIP_N ? o : STRIP_N;
    }
    hstrip_state[k] = 1; hstrip_sel[k] = 0; hsc[2 + NEV + k] = hsc_t[2 + NEV + k] = 0;
    LOG("tira %s (id %lu): %d directos", cats[k], id, hstrip[k].n);
}
#ifndef EV_REFRESH_S
#define EV_REFRESH_S 300   /* refresco periodico de la tira en el Inicio */
#define EV_AWAY_S 60       /* al volver al Inicio (de un directo, ajustes...) */
#endif
static u64 ev_t_loaded = 0, ev_t_home = 0;
/* v1.6: la tira se pide al entrar (con la pantalla "Cargando eventos..." SOLO esa primera vez) y despues se REFRESCA en
 * segundo plano: cada 5 min en el Inicio, al volver al Inicio si pasaron 60 s, y a los 30 s si fallo. Las tarjetas viejas
 * quedan en pantalla hasta que llega la lista nueva (y si el refresco falla se conserva la anterior); no hay espera ni
 * pantalla de carga: el pedido corre en un hilo y el hilo principal solo aplica el resultado. */
static lwp_t evt_th = LWP_THREAD_NULL; static volatile int evt_res = 0; static klist_t evt_nw; static char evt_err[220];
static void events_apply(klist_t nw, int r) {
    char oldsel[48] = "";
    if (ev_state > 0 && ev_n && ev_sel[0] < ev_live.n) snprintf(oldsel, sizeof oldsel, "%s", ev_live.v[ev_sel[0]].slug);
    ev_t_loaded = gettime();
    if (r < 0 && ev_live.n) { klist_clear(&nw); dlog("tira Eventos: no se pudo refrescar, queda la lista anterior (%d)", ev_live.n); return; }
    if (r < 0) klist_clear(&nw);
    { klist_t *L = &nw; int i, o = 0; for (i = 0; i < L->n; i++) { if (hidden_by_filter(&L->v[i])) continue; if (o != i) { L->v[o] = L->v[i]; if (i < KEV_OUT && o < KEV_OUT) kw_evx[o] = kw_evx[i]; } o++; } L->n = o; }
    klist_clear(&ev_live); ev_live = nw;
    klist_clear(&ev_feat);
    ev_n = 0;
    if (ev_live.n) ev_kind[ev_n++] = EVK_LIVE;
    ev_state = r < 0 && !ev_n ? -1 : 1;   /* listo (con o sin tira); -1: fallo, tampoco hay tira */
    /* si la fila de eventos no existe, el foco y el scroll pasan a la fila valida mas cercana */
    if (!home_row_ok(home_row)) { int n = home_row_step(home_row, 1); home_row = home_row_ok(n) ? n : home_row_step(home_row, -1); if (!home_row_ok(home_row)) home_row = 0; }
    if (!home_row_ok(home_srow)) { int n = home_row_step(home_srow, 1); home_srow = home_row_ok(n) ? n : home_row_step(home_srow, -1); if (!home_row_ok(home_srow)) home_srow = 0; }
    { int k, keep = -1; for (k = 0; oldsel[0] && k < ev_live.n; k++) if (!strcmp(ev_live.v[k].slug, oldsel)) keep = k;
      ev_sel[0] = keep >= 0 ? keep : 0; if (keep < 0) hsc[HROW_EV0] = hsc_t[HROW_EV0] = 0; }
    dlog("tira Eventos: %d tarjetas (%s)", ev_live.n, ev_n ? "visible" : "oculta: no hay eventos");
    home_anim = 1;
}
/* primera carga: bloquea con la pantalla de carga */
static void load_events(void) {
    char err[220] = ""; int r; klist_t nw = { NULL, 0, 0 };
    ui_backdrop_suspend(1);
    sui_busy("KickWii", T("Cargando eventos..."));
    BUSY(r = kw_events(&nw, err, sizeof err));
    if (r < 0) dlog("eventos: %s", err);
    sui_busy_end();
    ui_backdrop_suspend(0);
    events_apply(nw, r);
}
static void *events_thread(void *a) {
    (void)a;
    evt_res = kw_events_bg(&evt_nw, evt_err, sizeof evt_err, &evt_cancel);
    evt_done = 1;
    return NULL;
}
/* refresco en segundo plano: no hace nada si ya hay uno en curso */
static void events_refresh_start(void) {
    if (evt_run) return;
    evt_nw.v = NULL; evt_nw.n = 0; evt_nw.cap = 0; evt_err[0] = 0; evt_cancel = 0; evt_discard = 0; evt_done = 0; evt_res = 0;
    if (LWP_CreateThread(&evt_th, events_thread, NULL, NULL, 128 * 1024, 30) < 0) { evt_th = LWP_THREAD_NULL; evt_done = 1; ev_t_loaded = gettime(); dlog("tira Eventos: no se pudo crear el hilo de refresco"); return; }
    evt_run = 1;
}
/* cada cuadro: si el refresco termino, se junta el hilo y se aplica la lista nueva */
static void events_refresh_poll(void) {
    if (!evt_run || !evt_done) return;
    LWP_JoinThread(evt_th, NULL); evt_th = LWP_THREAD_NULL; evt_run = 0;
    if (evt_discard) { klist_clear(&evt_nw); evt_discard = 0; return; }   /* cambio de idioma/filtro mientras se pedia: la lista ya no sirve */
    if (evt_res < 0) dlog("eventos: %s", evt_err); else kw_events_publish();
    { klist_t nw = evt_nw; evt_nw.v = NULL; evt_nw.n = 0; events_apply(nw, evt_res); }
}
/* salida: cancela el refresco; devuelve 1 si el hilo no termino (no se cierra la red de IOS) */
static int events_refresh_stop(void) {
    u64 t0 = gettime();
    if (!evt_run) return 0;
    evt_cancel = 1;
    while (!evt_done && ticks_to_millisecs(gettime() - t0) < 400) usleep(5000);
    if (!evt_done) return 1;
    LWP_JoinThread(evt_th, NULL); evt_th = LWP_THREAD_NULL; evt_run = 0;
    klist_clear(&evt_nw);
    return 0;
}
/* cada tarjeta ya es un directo/canal concreto: se abre directo, sin otro pedido */
static void open_event(int j, int i) {
    if (j >= ev_n || i >= ev_items(j)) return;
    ev_sel[j] = i;
    kstream_t r = ev_kind[j] == EVK_FEAT ? ev_feat.v[i] : ev_live.v[i];
    dlog("evento \"%s\" -> canal %s", r.bio, r.slug);
    if (ev_kind[j] != EVK_FEAT) { r.bio[0] = 0; r.banner[0] = 0; }   /* eran del evento, no del canal */
    open_channel(r.live ? &r : NULL, r.slug);
}
static int demo_exit_at = 0;
static int last_px = -1, last_py = -1, last_pv = 0, last_screen = -1;
static u64 last_full = 0;

/* v1.8.3: "Reiniciar" del menu HOME: deja la app como recien abierta sin volver a cargar el .dol (sirve igual en el canal y en
 * el Homebrew Channel). Video, chat y puntos se frenan por el mismo camino que al salir de un directo. */
static void soft_reset(void) {
    dlog("reinicio: pedido desde el menu HOME (pantalla %d, mirando %d)", screen, playing);
    guard_where("reinicio");
    gfx_noclip(); gfx_clear(0x000000); gfx_present();
    stop_watch();
    wii_fx_set_watch(0);
    intro_music_stop();
    while (ui_overlay_open()) ui_overlay_leave();
    ui_backdrop_suspend(0); ui_set_backdrop(draw_home);
    sui_busy_end();
    ui_notice(NULL); net_notice = NULL; sh_net_hold(0);
    screen = prev_screen = SCR_HOME; last_screen = -1; curpic = NULL;
    watching_clip = watching_vod = 0; watch_chat_started = 0; layout_grace = 0;
    sel = scroll = scroll_t = rsel = rscroll = cat_sel = bsel = 0;
    search_q[0] = search_err[0] = 0; klist_clear(&results);
    live_loaded = 0; clips_loaded = 0; chan_focus = 0;
    watch_details = 1; home_row = home_srow = 0; nav_focus = -1;
    memset(&active_category, 0, sizeof(active_category));
    events_reset(); strips_reset();
    in_home_latch = 0; quit = 0;
    home_exit_clear(); (void)home_take_closed();
    in_flush();
}

int main(int argc, char **argv) {
    updater_set_launch_path(argc > 0 && argv ? argv[0] : NULL);   /* v1.8.6: el actualizador HBC escribe donde se abrio (USB o SD) */
    kickwii_mem2_init();
    gfx_init();
    input_init();
#ifdef TEST_SD_AS_USB
    /* SOLO pruebas en Dolphin (no emula discos USB): la SD virtual se monta como "usb:" y no hay "sd:" */
    { extern const DISC_INTERFACE __io_wiisd; fat_ok = fatMountSimple("usb", &__io_wiisd); }
#else
    fat_ok = fatInitDefault();
#endif
    tp_init();
    wii_fx_init();
    curl_global_init(CURL_GLOBAL_DEFAULT);
    i18n_init();               /* default: Wii system language; English for any other console language */
    k_lang_default_from_ui();  /* stream-language filter default follows it until the user picks one */
    nand_ok = nandfs_init();   /* canal WAD: guardar en la memoria interna si no hay SD ni USB (Wii mini) */
    if (fat_ok || nand_ok) cfg_load();    /* a language saved on SD/USB overrides the console language */
    t_start = gettime();
    dlog_init(fat_ok);
    sh_ca_init();
    guard_init();   /* vigilante del hilo principal (HOME de emergencia, log, corta sockets) */
    dlog("KickWii " TV_VERSION " | IOS %d | pantalla %s | SD %s", IOS_GetVersion(), gfx_widescreen() ? "16:9" : "4:3", fat_ok ? "ok" : "no");
    dlog("almacenamiento: sd:/ %s, usb:/ %s, nand %s", fs_dev_mounted("sd:/") ? "montada" : "no", fs_dev_mounted("usb:/") ? "montado" : "no", nand_ok ? nandfs_dir() : "no"); { extern char nandfs_why[]; dlog("nand: %s", nandfs_why); }
    hw_log_info(dlog);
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
    tvlink_init();
    thumbs_init();
    ui_set_backdrop(draw_home);
    rebuild_filter();
    home_cfg_load();     /* v1.8.3: vibracion y sonido de la interfaz */
    home_first_run();    /* v1.8.3: la primera vez: pantalla de datos de guardado (v1.8.5: solo en el canal WAD) */
    int net;
restart:                 /* v1.8.3: "Reiniciar" del menu HOME vuelve aca (ver soft_reset) */
    net = intro_run();          /* intro con la imagen de carga + Clair de lune; la red se inicia en paralelo */
#ifdef KBD_BENCH
    { char kbq[40] = ""; ui_set_backdrop(draw_home); sui_text_input(T("Buscar"), T("Escrib\xc3\xad el nombre de un canal"), kbq, sizeof(kbq) - 1); quit = 1; }
#endif
    if (quit) { dlog("HOME durante la intro: salgo sin cargar"); }
    else if (!net) {   /* r5: aviso fijo (antes un toast de 4.3 s) hasta que la red aparezca o se reintente.
                   * r7: se arma ANTES de cargar la lista, asi aparece apenas se rinde la intro (20 s) y sin el toast de error */
        net_notice = hw_console() == HW_MINI ? T("Sin conexi\xc3\xb3n de red. La Wii mini necesita un adaptador LAN USB (activalo una vez con Ethernet Enabler).")
                                             : T("Sin conexi\xc3\xb3n de red; toc\xc3\xa1 Actualizar para reintentar.");
        ui_notice(net_notice); dlog("red: sin conexion, aviso fijo en pantalla");
        sh_net_hold(1); load_live(1); sh_net_hold(0);   /* la pantalla muestra "sin red" en vez de quedar en "Cargando..." */
    }
    else {
        check_server();
        if(auth_due())auth_ensure();
        load_live(1);
    }
#ifdef POLL_DEMO
    { char oc[48]; if (net && sh_cfg_read("abrir-canal.txt", oc, sizeof(oc)) && oc[0]) { open_channel(NULL, oc); if (sh_cfg_read("ver-ya.txt", oc, sizeof(oc)) && chan.live > 0) start_watch(); } }   /* solo capturas de prueba */
    {   /* solo pruebas: "abrir-vod.txt" = "slug [indice]" abre el canal y reproduce ese VOD */
        char ov[64]; int vi = 0, tsec = 0;
        if (net && sh_cfg_read("abrir-vod.txt", ov, sizeof(ov)) && ov[0]) {
            char *sp = strchr(ov, ' '); if (sp) { *sp = 0; vi = atoi(sp + 1); }
            open_channel(NULL, ov); show_vods(); start_vod(vi);
        }
        if (sh_cfg_read("salir-en.txt", ov, sizeof(ov)) && (tsec = atoi(ov)) > 0) demo_exit_at = tsec;   /* salida "desde la app" tras N s */
    }
#endif
#ifdef KTV_DEMO
    if (net) demo_load();
#endif
    while (SYS_MainLoop() && !quit) {
        { static int nn = 0; if (net_notice && ++nn >= 30) { nn = 0; net_notice_update(); } }   /* la red puede aparecer sola (hilo de la intro) */
        guard_where("loop: log");
        dlog_flush(0);
        /* la revision periodica de la sesion (cada ~58 min o al vencer el token) ya no corre
           mientras se mira un directo: cortaba el chat y hacia un pedido HTTP bloqueante en el hilo
           principal (si se trababa, imagen congelada + audio + botones muertos). Se hace al salir del
           directo; enviar un mensaje con el token vencido lo renueva igual (401 -> renovar). */
        if(screen!=SCR_WATCH&&auth_due()){guard_where("loop: auth_ensure");chat_stop();thumbs_pause(1);auth_ensure();thumbs_pause(0);}
        guard_where("loop: botones");

        u32 d = in_poll();
        if (home_take_closed()) { last_px = -10000; fs_details_was = fs_osd_was = -1; fs_last_pic = NULL; osd_t = gettime(); curpic = NULL; }   /* v1.8.3: se cerro el menu HOME: redibujar */
#ifdef KTV_DEMO
        d |= demo_tick();
#endif
#ifdef TEST_EMOGRID   /* solo pruebas: abre el selector de emotes (sin login) en el inicio, o 25 s despues de empezar a ver un directo (TEST_EMOGRID_WATCH) */
        { static int st = 0; static u64 tw = 0, tb = 0;
          if (!tb) tb = gettime();
          if (!tw && screen == SCR_WATCH) tw = gettime();
#ifdef TEST_EMOGRID_WATCH
          if (!st && tw && ticks_to_millisecs(gettime() - tw) > 25000) {
#else
          if (!st && screen == SCR_HOME && ticks_to_millisecs(gettime() - tb) > 30000) {
#endif
              st = 1; char o[64]; dlog("emogrid: abro el selector");
#ifdef TEST_EMOGRID_WATCH
              thumbs_pause(1);
#endif
              emote_pick(TEST_EMOGRID, o, sizeof o); dlog("emogrid: cerrado (%s)", o); quit = 1; } }
#endif
#ifdef TEST_BIGEMO   /* solo pruebas: viendo un directo, inyecta mensajes de chat con emotes (GIF grandes incluidos) a los 15 s y cada 20 s (necesita -DAUTOTEST_EMOTES) */
        { static u64 tw = 0, tl = 0; static int cnt = 0;
          if (!tw && screen == SCR_WATCH) tw = gettime();
          if (tw && cnt < 6 && ticks_to_millisecs(gettime() - (tl ? tl : tw)) > (tl ? 20000u : 15000u)) { tl = gettime(); cnt++; chat_test_inject(); dlog("bigemo: mensajes inyectados (%d)", cnt); } }
#endif
#ifdef TEST_KBEMO   /* solo pruebas: a los 20 s en el Inicio abre el teclado del chat con 20 emotes (ver auth_kb_test) */
        { static int st = 0; static u64 tb = 0; extern void auth_kb_test(void);
          if (!tb) tb = gettime();
          if (!st && screen == SCR_HOME && ticks_to_millisecs(gettime() - tb) > 20000) { st = 1; auth_kb_test(); dlog("kbtest: listo"); } }
#endif
#ifdef TEST_LAYER   /* solo pruebas: a los 25 s en el Inicio abre UNA capa modal (1 teclado de Buscar, 2 QR de votar, 3 texto, 4 confirmar, 5 lista Calidad, 6 selector de emotes) para probar que HOME sale desde ella */
        { static int st = 0; static u64 tb = 0;
          if (!tb) tb = gettime();
          if (!st && screen == SCR_HOME && ticks_to_millisecs(gettime() - tb) > 25000) {
              st = 1; dlog("layer: abro la capa %d", TEST_LAYER);
              if (TEST_LAYER == 1) { char kbq[40] = ""; sui_text_input(T("Buscar"), T("Escrib\xc3\xad el nombre de un canal"), kbq, sizeof(kbq) - 1); }
              else if (TEST_LAYER == 2) social_poll_vote("westcol", "Opcion A");
              else if (TEST_LAYER == 3) sui_text_view(T("Ayuda"), T("A/B: volver"), help_text());
              else if (TEST_LAYER == 4) sui_confirm(T("Filtro"), T("Prueba de confirmacion"));
              else if (TEST_LAYER == 5) { char *it[3] = { (char *)"uno", (char *)"dos", (char *)"tres" }; int ch = 0; sui_list(T("Calidad del video"), T("A: aplicar   B: volver"), it, 3, &ch); }
              else if (TEST_LAYER == 6) { char o[64]; emote_pick("xqc", o, sizeof o); }
              dlog("layer: volvio de la capa (quit=%d)", quit);
#ifdef TEST_LAYER_REPEAT   /* solo pruebas: vuelve a abrir la capa 4 s despues de cerrarla (B), hasta TEST_LAYER_REPEAT veces */
              { static int nrep = 0; if (!quit && ++nrep < TEST_LAYER_REPEAT) { st = 0; tb = gettime() - millisecs_to_ticks(21000); } }
#endif
          } }
#endif
        int k;
        int kb_chat_toggle = 0;
        while ((k = in_key()) != 0) {
            if (k == 13) d |= WPAD_BUTTON_A;
            else if (k == 27) d |= WPAD_BUTTON_B;
            else if (k == 's' || k == '/') d |= WPAD_BUTTON_1;
            else if (screen == SCR_WATCH && (k == 'c' || k == 'C')) kb_chat_toggle = 1;
        }
#ifdef POLL_DEMO
        if (demo_exit_at && ticks_to_millisecs(gettime() - t_start) > (u64)demo_exit_at * 1000) { dlog("DEMO: salida pedida desde la app"); quit = 1; break; }
#endif
        if ((d & WPAD_BUTTON_HOME) || in_home_latch) break;
        intro_music_tick();
        int plus_go = in_plus_edge(d);
        int minus_go = in_minus_edge(d);
        ui_begin(d);
        h_act = HA_NONE; s_act = 0; c_act = 0; b_act=0;rec_pick=-1; cl_act = 0; vod_act = 0; fol_act = 0;
        if (in_ptr.valid && !in_ptr.virt) nav_focus = -1;

        if (screen == SCR_WATCH) {
            wii_fx_set_watch(1);
#ifdef AUTOTEST
            at_stats();
#endif
            ui_set_backdrop(NULL);
            thumbs_pause(1);

            int osd_vis = ticks_to_millisecs(gettime() - osd_t) < 5000 || tp_state() != TP_PLAYING || tp_paused();
            u32 med12 = d & (WPAD_BUTTON_1 | WPAD_BUTTON_2);   /* clip/VOD: 1/2 = -10 s / +10 s */
            static int wpx = -1, wpy = -1, wpv = 0;
            int wmoved = in_ptr.valid && (abs(in_ptr.x - wpx) + abs(in_ptr.y - wpy) >= 3 || !wpv);
            wpx = in_ptr.x; wpy = in_ptr.y; wpv = in_ptr.valid;
            if (wmoved) { osd_t = gettime(); tp_note_ptr(); }   /* mover el puntero muestra los controles */
#ifdef POLL_DEMO
            { static u64 pl_t = 0; static int pl_n = 0;
              if (wmoved && pl_n < 12) { pl_n++; dlog("PTR mov x=%d y=%d valid=%d virt=%d", in_ptr.x, in_ptr.y, in_ptr.valid, in_ptr.virt); }
              if (!pl_t || ticks_to_millisecs(gettime() - pl_t) > 5000) { pl_t = gettime(); dlog("PTR estado x=%d y=%d valid=%d virt=%d", in_ptr.x, in_ptr.y, in_ptr.valid, in_ptr.virt); } }
#endif
            if (kseek_drag || kvol_drag) osd_t = gettime();   /* arrastrando: que la banda no se oculte */
            if (watching_media()) {
                if (plus_go && !chat_col_ok()) {
                    ui_toast(T("Los clips no tienen chat."));
                    osd_t = gettime();   /* PLUS se saca de d: si no se toca osd_t, el toast queda detras del video */
                }
                /* no cancelar el flanco aca: plus_go ya se consumio arriba; cancelar
                   cada cuadro vacia la ventana de 90 ms y el toast nunca aparece */
                if (watch_details && !chat_col_ok()) watch_details = 0;   /* un clip nunca muestra la columna de chat (el VOD si: repeticion) */
                d &= ~(WPAD_BUTTON_PLUS | WPAD_BUTTON_MINUS | WPAD_BUTTON_1 | WPAD_BUTTON_2);
                minus_go = 0;   /* el follow usa minus_go, no d; si no, - abre Seguir en un VOD */
            }
#ifdef POLL_DEMO
            { static int lastdet=-1; if (d || watch_details!=lastdet) { dlog("DBG d=%08x plus_go=%d media=%d det=%d clip=%d vis=%d", (unsigned)d, plus_go, watching_media(), watch_details, watching_clip, osd_vis); dlog_flush(1); } lastdet=watch_details; }
#endif
            /* v1.8: puntos del canal y recompensas diarias, solo en directos con la Cuenta TV vinculada (nunca VOD/clip
               ni con solo el login web). El hilo trae saldo y desafios; la recompensa solo se reclama a mano: boton con el
               puntero o A sin puntero (con la columna del chat o la barra a la vista). Va antes que la encuesta: mientras se
               ve el boton, A (sin puntero) reclama y, con un reclamo en vuelo, A se consume (no abre el QR ni alterna la barra). */
            {
                points_tick(!watching_media() && tvlink_ready());
                const char *pt = points_take_toast();
                if (pt) { ui_toast(pt); osd_t = gettime(); pts_force = 1; }
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid && !watching_media() && pts_show_claim() &&
                    ((watch_details && chat_col_ok()) || osd_vis)) {
                    if (points_claimable()) points_claim();
                    d &= ~WPAD_BUTTON_A; osd_t = gettime(); pts_force = 1;
                }
                static int pts_was = -1;
                int pts_now = (points_visible() ? 1 : 0) | (points_claimable() ? 2 : 0) | (points_claiming() ? 4 : 0) | ((in_ptr.valid && pts_show_claim()) ? 8 : 0) | (int)((points_balance() & 0xFFFFF) << 4);
                if (pts_now != pts_was) { pts_was = pts_now; pts_force = 1; fs_osd_was = -1; }
            }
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
            if (chat_col_ok() && (plus_go || kb_chat_toggle)) { watch_details = !watch_details; osd_t = gettime();
                layout_grace = gettime();
                /* + changes presentation, never tears down a running worker. */
                if (watch_details && !watch_chat_started) {
                    watch_chat_started = 1; chat_start(&pinfo);
                }}
            chat_set_visible(watch_details && !watching_media());   /* v1.3: avisos/encuestas en pausa con el chat oculto */
            guard_where("watch: tp_picture");
            curpic = tp_picture();
            guard_where("watch: dibujo");
            
#ifdef OLD_PTR   /* SOLO medicion "antes": el puntero repinta todo como en la 1.5 */
            int wrote = watch_frame(d != 0 || wmoved || kseek_drag || kvol_drag || (in_ptr.held & WPAD_BUTTON_A), 0);
#else
            /* v1.8.2: mantener A apretado ya no repinta toda la interfaz en cada cuadro: solo al apretar (d) y al soltar */
            static int helda_was = 0; int helda = (in_ptr.held & WPAD_BUTTON_A) != 0, helda_edge = helda != helda_was; helda_was = helda;
            int wrote = watch_frame(d != 0 || kseek_drag || kvol_drag || helda_edge || pts_force, wmoved);
#endif
            pts_force = 0;
            guard_where("watch: acciones");
            if(watching_media()){watch_social_pressed=0;chat_write_pressed=0;}
            {   /* interfaz nueva: controles de la banda (puntero) y atajos nuevos: Arriba pausa/reanuda,
                   Abajo vuelve al vivo, en clip/VOD 1/2 = -10 s/+10 s */
                int ca = kctl_act, media = watching_media(); double cv = kctl_val; u32 cb = kctl_btn;
                kctl_act = 0; kctl_btn = 0;
                if (ca == KA_BTN && media && (cb & (WPAD_BUTTON_1 | WPAD_BUTTON_2))) { ca = KA_SEEK; cv = tp_position() + ((cb & WPAD_BUTTON_2) ? 10 : -10); }
                if (!ca && (d & WPAD_BUTTON_UP)) ca = KA_PAUSE;
                else if (!ca && (d & WPAD_BUTTON_DOWN)) ca = KA_LIVE;
                else if (!ca && media && med12) { ca = KA_SEEK; cv = tp_position() + ((med12 & WPAD_BUTTON_2) ? 10 : -10); }
                if (ca && ca != KA_OSD) osd_t = gettime();
                if (ca == KA_PAUSE) { if (media && tp_state() == TP_ENDED) tp_seek(0); else tp_pause(!tp_paused()); }
                else if (ca == KA_MUTE) { int v = tp_volume(); if (v > 0) { kvol_before = v; tp_set_volume(0); } else tp_set_volume(kvol_before > 0 ? kvol_before : 160); }
                else if (ca == KA_VOL) tp_set_volume((int)cv);
                else if (ca == KA_LIVE) {
                    if (media) ;
                    else if (tp_paused() || tp_live_delay() >= 2) tp_go_live();
                    else ui_toast(T("Ya est\xc3\xa1s en vivo."));
                }
                else if (ca == KA_SEEK) { if (media) tp_seek(cv); }
                else if (ca == KA_OSD) osd_t = osd_vis ? 0 : gettime();
                else if (ca == KA_LAYOUT) {
                    if (media && !watching_vod) ui_toast(T("Los clips no tienen chat."));
                    else { watch_details = !watch_details; layout_grace = gettime();
                        if (watch_details && !watch_chat_started) { watch_chat_started = 1; chat_start(&pinfo); } }
                }
                else if (ca == KA_BTN) { if (cb == WPAD_BUTTON_MINUS) { if (!media) minus_go = 1; } else d |= cb; }
                else if (ca == KA_QUAL) {
                    if (media) ui_toast(T("Los clips y VODs se ven en 360p."));
                    else if (k_server[0]) ui_toast(T("Con servidor companion la calidad se elige en Ajustes > Modo de video."));
                    else {
                        char *it[3] = { (char *)T("Autom\xc3\xa1tica (hasta 360p)"), (char *)T("160p (liviana)"), (char *)T("Solo audio") };
                        int ch = tp_quality();
                        u32 r = sui_list(T("Calidad del video"), T("A: aplicar   B: volver"), it, 3, &ch);
                        if (r == WPAD_BUTTON_HOME) { quit = 1; break; }
                        if (r == WPAD_BUTTON_A && ch != tp_quality()) tp_set_quality(ch);
                        thumbs_pause(1); fs_details_was = fs_osd_was = -1; fs_last_pic = NULL; osd_t = gettime(); curpic = NULL;
                        continue;
                    }
                }
                if (ca) UI.consumed = 1;
            }
            if (vod_act == 1 && !watching_media()) { start_vod(vod_arg); continue; }
            if(watch_social_pressed||(minus_go||(d&WPAD_BUTTON_2))){int sub=watch_social_pressed?watch_social_pressed==2:!!(d&WPAD_BUTTON_2);watch_social_pressed=0;chat_stop();social_screen(pinfo.slug,sub);if(watch_chat_started)chat_start(&pinfo);thumbs_pause(1);fs_details_was=fs_osd_was=-1;fs_last_pic=NULL;osd_t=gettime();curpic=NULL;continue;}
            
            if(chat_write_pressed||(d&WPAD_BUTTON_1)){chat_write_pressed=0;if(!auth_ready()){chat_stop();auth_screen();if(watch_chat_started)chat_start(&pinfo);}if(auth_ready()&&!watch_chat_started){watch_chat_started=1;chat_start(&pinfo);}if(auth_ready())auth_compose(pinfo.slug,pinfo.broadcaster_user_id);thumbs_pause(1);fs_details_was=fs_osd_was=-1;fs_last_pic=NULL;osd_t=gettime();curpic=NULL;continue;}

            /* v1.8.6: auto-reconnect on live stream / Wi-Fi drop (bounded retries, cancelable with B/HOME) */
            if (!watching_media()) {
                int st = tp_state();
                if (st == TP_PLAYING && (tp_has_video() || tp_has_audio())) {
                    if (recon_tries || recon_active) recon_reset();
                } else if (st == TP_ERROR) {
                    if (!recon_active && recon_tries < RECON_MAX) {
                        recon_active = 1;
                        recon_tries++;
                        recon_next_t = gettime() + millisecs_to_ticks((u32)(recon_tries * 2000));
                        osd_t = gettime();
                        dlog("watch: corte detectado, reintento %d/%d", recon_tries, RECON_MAX);
                    } else if (recon_active && gettime() >= recon_next_t) {
                        static char rurl[4096];
                        char rref[300], rerr[220] = "";
                        int rmaxh = 360;
                        /* v1.8.6: pedir la URL ANTES de tp_stop(): si falla, el reproductor sigue en TP_ERROR
                         * y los reintentos siguientes (2..RECON_MAX) se programan; si no quedan, se ve el error. */
                        int got = kw_play_url(&pinfo, rurl, sizeof(rurl), rref, sizeof(rref), &rmaxh, rerr, sizeof(rerr));
                        if (in_home_latch) {
                            /* HOME durante el pedido: el bucle principal sale / abre el menu HOME */
                            recon_active = 0;
                        } else if (!got && rerr[0] && strstr(rerr, home_txt_cancelled())) {
                            /* B durante el pedido corto la conexion: cancelar la reconexion y volver atras */
                            dlog("watch: reconexion cancelada con B");
                            guard_where("watch: B -> stop_watch (reconexion)");
                            stop_watch(); screen = watching_clip ? SCR_CLIPS : SCR_CHAN; watching_clip = 0; watching_vod = 0;
                            continue;
                        } else if (got) {
                            recon_active = 0;
                            tp_stop();
                            tp_set_limits(rmaxh, rref);
                            tp_play(rurl, VM_AUTO);
                        } else {
                            recon_active = 0;   /* sigue en TP_ERROR: reprograma si recon_tries < RECON_MAX, si no muestra el error */
                            dlog("watch: reintento %d/%d fallo: %s", recon_tries, RECON_MAX, rerr);
                        }
                        osd_t = gettime();
                    }
                }
            }
            if (!wrote) { guard_where("watch: vsync"); VIDEO_WaitVSync(); }
            if (d & WPAD_BUTTON_B) { guard_where("watch: B -> stop_watch"); stop_watch(); screen = watching_clip ? SCR_CLIPS : SCR_CHAN; watching_clip = 0; watching_vod = 0; }
            if (d & WPAD_BUTTON_LEFT) { tp_set_volume(tp_volume() - 24); osd_t = gettime(); }
            if (d & WPAD_BUTTON_RIGHT) { tp_set_volume(tp_volume() + 24); osd_t = gettime(); }
            /* vis se calcula arriba, antes de tocar osd_t: si no, A nunca vuelve a mostrar el OSD */
            if ((d & WPAD_BUTTON_A) && !UI.consumed) osd_t = osd_vis ? 0 : gettime();
            else if (d) osd_t = gettime();
            continue;
        }

        /* pantallas con interfaz: redibujar solo si hace falta */
        wii_fx_set_watch(0);
        if (last_screen >= 0 && last_screen != SCR_WATCH && screen != last_screen) wii_fx_start_transition();
        if (d & WPAD_BUTTON_B) wii_fx_play(WII_SFX_BACK);
        u64 now = gettime();
        int moved = abs(in_ptr.x - last_px) + abs(in_ptr.y - last_py) >= 2 || in_ptr.valid != last_pv;
        int ms = ticks_to_millisecs(now - last_full);
        int dirty = d || moved || scroll != scroll_t || screen != last_screen || ms >= 250 || home_anim || plus_go || minus_go || wii_fx_animating();
        if (!dirty) { VIDEO_WaitVSync(); continue; }
        wii_fx_frame_begin();
        thumbs_frame();
        {   /* interfaz nueva: al cambiar de pantalla o de destacado se sueltan las miniaturas que ya no se ven */
            static int trim_sig = -1; int sg = screen * 65536 + (screen == SCR_HOME ? sel * 8 + home_srow : 0);
            if (sg != trim_sig) { trim_sig = sg; thumbs_trim(3u << 20); }
        }
        if (screen == SCR_FOLLOW && screen != last_screen && (!fol_loaded || follow_changed())) load_follows();
        if (screen == SCR_HOME) { ui_set_backdrop(draw_home); draw_home(); }
        else if (screen == SCR_LIVE) { ui_set_backdrop(draw_live); draw_live(); }
        else if (screen == SCR_FOLLOW) { ui_set_backdrop(draw_follow); draw_follow(); }
        else if (screen == SCR_SEARCH) { ui_set_backdrop(draw_search); draw_search(); }
        else if(screen==SCR_BROWSE){ui_set_backdrop(draw_browse);draw_browse();}
        else if(screen==SCR_CLIPS){ui_set_backdrop(draw_clips);draw_clips();}
        else if(screen==SCR_VODS){ui_set_backdrop(draw_vods);draw_vods();}
        else { ui_set_backdrop(draw_channel); draw_channel(); }
#ifdef KTV_DEMO
        { static int ls = -1; if (screen != ls) { dlog("DBG pantalla %d -> %d srow=%d hv=%d", ls, screen, home_srow, hv); ls = screen; } }
#endif
        ui_present();
        last_full = now; last_px = in_ptr.x; last_py = in_ptr.y; last_pv = in_ptr.valid; last_screen = screen;
        if (UI.consumed) d &= ~WPAD_BUTTON_A;
        else if ((d & WPAD_BUTTON_A) && !in_ptr.valid) { wii_fx_play(WII_SFX_CLICK); wii_fx_rumble(45); }

        /* acciones comunes: barra superior / lateral */
        int tb = 0;
        if (h_act >= 100) tb = h_act - 100;
        if (s_act >= 100) tb = s_act - 100;
        if (c_act >= 100) tb = c_act - 100;
        if(b_act>=100)tb=b_act-100;
        if(cl_act>=100)tb=cl_act-100;
        if(vod_act>=100)tb=vod_act-100;
        if(fol_act>=100)tb=fol_act-100;
        if (nav_focus >= 0) {   /* interfaz nueva: barra flotante (Arriba desde la primera fila) */
            if (nav_tab() < 0) nav_focus = -1;
            else {
                if (d & WPAD_BUTTON_LEFT) nav_focus = nav_focus > 0 ? nav_focus - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) nav_focus = nav_focus < NV_N - 1 ? nav_focus + 1 : nav_focus;
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid) { tb = nav_tb[nav_focus]; nav_focus = -1; }
                else if (d & (WPAD_BUTTON_DOWN | WPAD_BUTTON_B)) nav_focus = -1;
                d &= ~(WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT | WPAD_BUTTON_UP | WPAD_BUTTON_DOWN | WPAD_BUTTON_A | WPAD_BUTTON_B);
            }
        }
        if(tb==TB_BROWSE || (plus_go&&screen!=SCR_CLIPS&&screen!=SCR_VODS)){browse_enter();continue;}
        if(rec_pick>=0){kstream_t r=live.v[rec_pick];open_channel(&r,r.slug);continue;}
        if (tb == TB_HOME) { screen = SCR_HOME; home_row = home_srow = 0; if(active_category.id){memset(&active_category,0,sizeof(active_category));load_live(1);} continue; }
        if (tb == TB_LIVE) { screen = SCR_LIVE; if(active_category.id){memset(&active_category,0,sizeof(active_category));load_live(1);} continue; }
        if (tb == TB_FOLLOW) { screen = SCR_FOLLOW; continue; }
        if (tb == TB_SEARCH || ((d & WPAD_BUTTON_1)&&screen!=SCR_BROWSE)) { do_search(); continue; }
        if (tb == TB_SETTINGS) { settings(); continue; }
        if (tb == TB_RECENTS) { recents_screen(); continue; }
        if (tb == TB_ACCOUNT) { chat_stop(); if (auth_has_session()) account_screen(); else { auth_screen(); if (auth_ready()) account_screen(); } thumbs_pause(0); continue; }

        if (screen == SCR_HOME) {
            int ncards = nflt + (live_more ? 1 : 0), ncat = active_category.id ? 0 : ncats + 1;
            switch (h_act) {
            case HA_OPEN: { const kstream_t *card = filtered_stream(h_arg); sel = h_arg; if (card) open_channel(card, card->slug); continue; }
            case HA_MORE: load_live(0); continue;
            case HA_LANG: next_language(); load_live(1); continue;
            case HA_REFRESH: load_live(1); continue;
            case HA_CAT: if (h_arg == 0) { cat_sel = 0; hcat = 0; sel = 0; hsc_t[0] = 0; rebuild_filter(); } else open_home_category(h_arg - 1); continue;
            case HA_SETTINGS: settings(); continue;
            case HA_STRIP: { int k = h_arg / 100, i = h_arg % 100; if (k < NSTRIP && i < hstrip[k].n) { kstream_t r = hstrip[k].v[i]; hstrip_sel[k] = i; open_channel(&r, r.slug); } continue; }
            case HA_STRIPALL: if (h_arg < home_nstrips()) open_home_category(h_arg); continue;
            case HA_EVENT: open_event(h_arg / 100, h_arg % 100); continue;
            case HA_RECENT: open_recent_idx(h_arg); continue;
            }
#ifdef KTV_DEMO
            { static int lr = -1, lh = 0; if (h_act != lh || home_row != lr) { dlog("DBG home: h_act=%d arg=%d fila=%d ptr=%d,%d,%d d=%x ayuda_x0=%d", h_act, h_arg, home_row, in_ptr.x, in_ptr.y, in_ptr.valid, (unsigned)d, ui_hint_x0); lr = home_row; lh = h_act; } }
#endif
            if (ev_want && !evt_run) { ev_want = 0; if (ev_state == 0 && !active_category.id) { load_events(); continue; } }
            events_refresh_poll();
            {   /* v1.6: refresco de la tira Eventos (ver load_events) */
                u64 now = gettime(); int away = ev_t_home && ticks_to_millisecs(now - ev_t_home) > 20000;
                ev_t_home = now;
                if (ev_state != 0 && !active_category.id && !(d & 0xFFFF)) {
                    long age = (long)ticks_to_secs(now - ev_t_loaded);
                    if (!evt_run && (ev_state < 0 ? age >= 30 : (age >= EV_REFRESH_S || (away && age >= EV_AWAY_S)))) { dlog("tira Eventos: refresco en segundo plano (%ld s%s)", age, away ? ", de vuelta al Inicio" : ""); events_refresh_start(); }
                }
            }
            if (strip_want >= 0) { int k = strip_want; strip_want = -1; if (k < home_nstrips()) load_strip(k); continue; }
            if (d & (WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT | WPAD_BUTTON_UP | WPAD_BUTTON_DOWN)) { if (in_ptr.virt) in_ptr.valid = 0; }
            if (!home_row_ok(home_row)) home_row = 0;
            if (d & WPAD_BUTTON_UP) { if (home_row > 0) home_row = home_row_step(home_row, -1); else nav_focus = NV_HOME; }
            else if (d & WPAD_BUTTON_DOWN) home_row = home_row_step(home_row, 1);
            if (d & (WPAD_BUTTON_UP | WPAD_BUTTON_DOWN)) home_srow = home_row;
            if (home_row == HROW_REC) {
                int nr = home_nrec();
                if (hrec >= nr) hrec = nr > 0 ? nr - 1 : 0;
                if (d & WPAD_BUTTON_LEFT)  hrec = hrec > 0 ? hrec - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) hrec = hrec < nr - 1 ? hrec + 1 : hrec;
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid && nr > 0) { open_recent_idx(hrec); continue; }
            } else if (home_row >= HROW_EV0 && home_row < HROW_ST0) {
                int j = home_row - HROW_EV0, n = ev_items(j);
                if (d & WPAD_BUTTON_LEFT)  ev_sel[j] = ev_sel[j] > 0 ? ev_sel[j] - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) ev_sel[j] = ev_sel[j] < n - 1 ? ev_sel[j] + 1 : ev_sel[j];
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid && n) { open_event(j, ev_sel[j]); continue; }
            } else if (home_row >= HROW_ST0) {
                int k = home_row - HROW_ST0, items = (hstrip_state[k] > 0 ? hstrip[k].n : 0) + 1;
                if (hstrip_sel[k] >= items) hstrip_sel[k] = items - 1;
                if (d & WPAD_BUTTON_LEFT)  hstrip_sel[k] = hstrip_sel[k] > 0 ? hstrip_sel[k] - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) hstrip_sel[k] = hstrip_sel[k] < items - 1 ? hstrip_sel[k] + 1 : hstrip_sel[k];
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid) {
                    if (hstrip_state[k] > 0 && hstrip_sel[k] < hstrip[k].n) { kstream_t r = hstrip[k].v[hstrip_sel[k]]; open_channel(&r, r.slug); continue; }
                    open_home_category(k); continue;
                }
            } else if (home_row == 0 && ncards) {
                if (d & WPAD_BUTTON_LEFT)  sel = sel > 0 ? sel - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) sel = sel < ncards - 1 ? sel + 1 : sel;
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid) {
                    if (sel < nflt) { const kstream_t *card = filtered_stream(sel); if (card) open_channel(card, card->slug); continue; }
                    load_live(0); continue;
                }
            } else if (home_row == 1) {
                if (d & WPAD_BUTTON_LEFT)  hcat = hcat > 0 ? hcat - 1 : 0;
                if (d & WPAD_BUTTON_RIGHT) hcat = hcat < ncat - 1 ? hcat + 1 : hcat;
                if ((d & WPAD_BUTTON_A) && !in_ptr.valid) { if (hcat == 0) { cat_sel = 0; sel = 0; hsc_t[0] = 0; rebuild_filter(); } else open_home_category(hcat - 1); continue; }
            }
            if (d & WPAD_BUTTON_2) load_live(1);
            if (minus_go) { next_language(); load_live(1); }
            if (d & WPAD_BUTTON_B) settings();
        } else if (screen == SCR_LIVE) {
            int ncards = nflt + (live_more ? 1 : 0);
            switch (h_act) {
            case HA_OPEN: { const kstream_t *card = filtered_stream(h_arg); sel = h_arg; if (card) open_channel(card, card->slug); continue; }
            case HA_MORE: load_live(0); continue;
            case HA_LANG: next_language(); load_live(1); continue;
            case HA_REFRESH: load_live(1); continue;
            case HA_CAT: cat_sel = h_arg; sel = 0; scroll_t = 0; rebuild_filter(); continue;
            case HA_SETTINGS: settings(); continue;
            }
            if ((d & WPAD_BUTTON_UP) && (sel < COLS || !ncards)) { nav_focus = NV_LIVE; d &= ~WPAD_BUTTON_UP; if (in_ptr.virt) in_ptr.valid = 0; }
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
            if((d&WPAD_BUTTON_UP)&&bsel<BCOLS){nav_focus=NV_CATS;d&=~WPAD_BUTTON_UP;if(in_ptr.virt)in_ptr.valid=0;}
            browse_move(d);
            if(b_act==5){screen=SCR_HOME;continue;}
            if(b_act==1 || ((d&WPAD_BUTTON_A)&&!in_ptr.valid&&browse_n)){browse_open();continue;}
            if(b_act==2 || (d&WPAD_BUTTON_1)){browse_search();continue;}
            if(b_act==3 || minus_go){browse_groups_dialog();continue;}
            if(b_act==4 || (d&WPAD_BUTTON_2)){kc_stop();browse_gen=-1;bsel=browse_top=0;browse_enter();continue;}
            if(d&WPAD_BUTTON_B)screen=SCR_HOME;
        } else if (screen == SCR_SEARCH) {
            int extra = search_extra(), n = results.n + extra, tot;
            search_rows(); tot = n + nsrow;
            if ((d & WPAD_BUTTON_LEFT) && rsel == 0 && !in_ptr.valid) { do_search(); continue; }   /* interfaz nueva: Izquierda vuelve al teclado */
            if ((d & WPAD_BUTTON_UP) && rsel == 0) { nav_focus = NV_SEARCH; d &= ~WPAD_BUTTON_UP; if (in_ptr.virt) in_ptr.valid = 0; }
            /* interfaz nueva: Arriba/Abajo saltan entre la fila de canales y la de transmisiones (misma columna);
               Izquierda/Derecha se mueven de a uno */
            if ((d & WPAD_BUTTON_DOWN) && rsel < n && nsrow > 0) { int c = rsel - rscroll; if (c < 0) c = 0; if (c > nsrow - 1) c = nsrow - 1; rsel = n + c; d &= ~WPAD_BUTTON_DOWN; if (in_ptr.virt) in_ptr.valid = 0; }
            else if ((d & WPAD_BUTTON_DOWN) && rsel >= n) d &= ~WPAD_BUTTON_DOWN;
            if ((d & WPAD_BUTTON_UP) && rsel >= n && n > 0) { int c = rscroll + (rsel - n); if (c > n - 1) c = n - 1; rsel = c; d &= ~WPAD_BUTTON_UP; if (in_ptr.virt) in_ptr.valid = 0; }
            if (d & (WPAD_BUTTON_UP | WPAD_BUTTON_LEFT)) { if (rsel > 0) rsel--; if (in_ptr.virt) in_ptr.valid = 0; }
            if (d & (WPAD_BUTTON_DOWN | WPAD_BUTTON_RIGHT)) { if (rsel < tot - 1) rsel++; if (in_ptr.virt) in_ptr.valid = 0; }
            if (!s_act && (d & WPAD_BUTTON_A) && !in_ptr.valid && tot) { s_act = rsel < n ? 1 : 3; s_arg = rsel < n ? rsel : rsel - n; }
            if (s_act == 1) {
                if (extra && s_arg == 0) open_channel(NULL, search_q);
                else { kstream_t r = results.v[s_arg - extra]; open_channel(&r, r.slug); }
                continue;
            }
            if (s_act == 3 && s_arg < nsrow) { kstream_t r = *srow[s_arg]; open_channel(&r, r.slug); continue; }
            if (s_act == 2) { do_search(); continue; }
            if (s_act == 4 || (d & WPAD_BUTTON_B)) screen = SCR_HOME;
        } else if (screen == SCR_FOLLOW) {
            if (d & (WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT | WPAD_BUTTON_UP | WPAD_BUTTON_DOWN)) { if (in_ptr.virt) in_ptr.valid = 0; }
            if (!frow_n(frow)) { int r; for (r = 0; r < 3; r++) if (frow_n(r)) { frow = r; break; } }
            if (d & WPAD_BUTTON_UP) {
                int r = frow - 1; while (r >= 0 && !frow_n(r)) r--;
                if (r >= 0) frow = r; else nav_focus = NV_FOLLOW;
            } else if (d & WPAD_BUTTON_DOWN) {
                int r = frow + 1; while (r < 3 && !frow_n(r)) r++;
                if (r < 3) frow = r;
            }
            if (fsel[frow] >= frow_n(frow)) fsel[frow] = frow_n(frow) ? frow_n(frow) - 1 : 0;
            if (d & WPAD_BUTTON_LEFT) fsel[frow] = fsel[frow] > 0 ? fsel[frow] - 1 : 0;
            if ((d & WPAD_BUTTON_RIGHT) && fsel[frow] < frow_n(frow) - 1) fsel[frow]++;
            if (!fol_act && (d & WPAD_BUTTON_A) && !in_ptr.valid && frow_n(frow)) { fol_act = frow + 1; fol_arg = fsel[frow]; }
            if (fol_act == 1 || fol_act == 3) {
                kstream_t c = fol[fol_act == 1 ? fol_live_idx[fol_arg] : fol_off_idx[fol_arg]];
                open_channel(c.live > 0 ? &c : NULL, c.slug); continue;
            }
            if (fol_act == 2) {
                int i, hit = -1;
                for (i = 0; i < ncats; i++) if (!strcmp(cats[i], fcats[fol_arg])) hit = i;
                if (hit >= 0) { cat_sel = hit + 1; sel = 0; scroll_t = 0; rebuild_filter(); screen = SCR_LIVE; }
                else browse_enter();
                continue;
            }
            if (fol_act == 4 || (d & WPAD_BUTTON_2)) { load_follows(); continue; }
            if (fol_act == 5 || (d & WPAD_BUTTON_B)) { screen = SCR_HOME; continue; }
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
            if (c_act == 3 || (d & WPAD_BUTTON_B)) { screen = (prev_screen == SCR_SEARCH || prev_screen == SCR_BROWSE || prev_screen == SCR_LIVE || prev_screen == SCR_FOLLOW) ? prev_screen : SCR_HOME; continue; }
            if (c_act == 9 || (d & WPAD_BUTTON_2)) { kstream_t c = chan; open_channel(&c, c.slug); }
        }
    }
    /* HOME / Salir. v1.6: salida ordenada y acotada (cada paso anota cuanto tardo en el log):
     *  1. el vigilante deja de leer HOME (seguia apretado y lanzaba su propia salida en paralelo) y pone un tope de 9 s;
     *  2. "Saliendo..." y se cortan los sockets; 3. los hilos de imagenes/emotes terminan y cierran su conexion;
     *  4. catalogo, chat (y su repeticion de VOD) y reproductor se frenan SIN esperas ciegas (antes kc_stop y la union de
     *     los hilos de video no tenian limite); 5. audio (ASND_End) y red (wiisocket_deinit) se cierran;
     *  6. el log se escribe y las tarjetas FAT se desmontan (nada a medio escribir); 7. pantalla en negro y exit() de
     *     libogc: con el stub del Homebrew Channel vuelve al HBC; sin stub (canal WAD) vuelve al menu de la Wii. */
    if (home_exit_mode() == HOME_EXIT_RESET) { soft_reset(); goto restart; }
    u64 ex0 = gettime();
    #define EXSTEP(n) dlog("salida: %s (%u ms)", n, (unsigned)ticks_to_millisecs(gettime() - ex0))
    int to_menu = 0, to_hbc = 0;
    if (home_exit_mode() == HOME_EXIT_HBC) {
        /* v1.8.5: "Homebrew Channel" del menu HOME. Con el stub de recarga (abierta desde el HBC) exit() vuelve al mismo
         * Homebrew Channel que la abrio. Sin stub (canal WAD) se lanza el Homebrew Channel instalado despues de cerrar todo. */
        to_hbc = !home_hbc_stub((const volatile unsigned int *)0x80001800);
        dlog("salida: Homebrew Channel (stub %d) -> %s", !to_hbc, to_hbc ? "lanzar el canal instalado" : "exit al stub");
    }
    if (home_exit_mode() == HOME_EXIT_MENU) {
        /* sin menu de la Wii instalado (Dolphin) SYS_RETURNTOMENU falla y deja todo a medio cerrar: ahi se sale como siempre */
        const volatile u32 *stub = (const volatile u32 *)0x80001800;
        u32 tmd = 0;
        int hbc = stub[1] == 0x53545542 || stub[2] == 0x53545542, es = ES_GetStoredTMDSize(0x0000000100000002ULL, &tmd);
        to_menu = hbc && es >= 0 && tmd > 0;
        dlog("salida: menu de la Wii (stub %d, es %d, tmd %u) -> %s", hbc, es, (unsigned)tmd, to_menu ? "directo" : "exit");
    }
    guard_exit_begin();
    dlog("salida: pedida desde '%s' (pantalla %d, mirando %d)", guard_get_where(), screen, playing);
    gfx_clear(C_BG);
    wordmark(SCR_W / 2 - 50, 200);
    gfx_text_c(&font_bold, SCR_W / 2, 250, T("Saliendo..."), C_DIM);
    gfx_present();
    /* v1.6 (ronda 5): lo anotado hasta aca (p.ej. la linea de cierre del selector de emotes al salir con HOME) se escribe YA,
     * con "Saliendo..." en pantalla y antes de cerrar hilos, red y tarjetas; antes dependia solo de la escritura final de abajo,
     * que en Dolphin se pierde. Es un append chico (unos cientos de bytes): no alarga la salida de forma medible. */
    dlog_flush(1);
    points_stop();                           /* v1.8: corta el pedido de puntos en curso (no espera) */
    guard_kill_socks(LWP_THREAD_NULL);
    wii_fx_shutdown();
    tp_shutdown_begin();
    int left = thumbs_shutdown();            EXSTEP("imagenes");
    kc_stop();                               EXSTEP("catalogo");
    chat_stop();                             EXSTEP("chat");
    left += tp_shutdown();                   EXSTEP("reproductor y audio");
    left += events_refresh_stop();           EXSTEP("eventos");
    dlog_flush(1);   /* v1.6 (ronda 5): los tiempos de cada paso quedan en log.txt aunque falle la escritura final */
    guard_kill_socks(LWP_THREAD_NULL);
    if (!left) { sh_net_shutdown();          EXSTEP("red"); }
    else dlog("salida: %d hilo(s) sin terminar; la red de IOS no se cierra", left);
    EXSTEP("fin; escribo el log");
    dlog_flush(1);
#ifdef TEST_EXIT_HOLD   /* solo pruebas: no sale; deja que Dolphin se pare solo y sincronice el log de la SD */
    for (;;) usleep(100000);
#endif
    if (atlog) fclose(atlog);
    if (fat_ok) { fatUnmount("sd:"); fatUnmount("usb:"); }
    input_shutdown();
    gfx_black_now();
    hw_shutdown();
    if (!guard_exit_claim()) { for (;;) usleep(100000); }   /* el vigilante ya esta en el paso final */
    /* v1.8.3: "Menu de Wii" va al menu de la Wii tambien desde el Homebrew Channel (hay stub en 0x80001800: se llama directo).
     * En el canal (WAD, sin stub) exit() ya hace SYS_RETURNTOMENU. Ajustes > Salir si vuelve al Homebrew Channel. */
    if (to_menu) SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
    if (to_hbc) {
        /* v1.8.5: canal WAD -> Homebrew Channel instalado (LULZ, OHBC, JODI, HAXX). Si no hay ninguno, al menu de la Wii. */
        /* el log y la SD/USB ya estan cerrados aca, asi que no se anota nada mas (la eleccion ya quedo en el log antes de cerrar) */
        s32 wi = WII_Initialize();
        if (wi >= 0) {
            for (int i = 0; i < HOME_HBC_TITLES; i++)
                WII_LaunchTitle(home_hbc_title(i));    /* si sale bien no vuelve */
        }
        /* sin menu de la Wii instalado (Dolphin) la llamada directa falla: ahi se sale con exit(), como "Menu de Wii" */
        u32 tmd = 0;
        if (ES_GetStoredTMDSize(0x0000000100000002ULL, &tmd) >= 0 && tmd > 0) SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
    }
    return 0;
}
