/*
 * KickWii - cabecera comun. Cliente NO OFICIAL (fan-made) de kick.com para la Wii
 * (Homebrew Channel, libogc). Interfaz estilo kick.com: tema oscuro, acento verde
 * #53FC18, tarjetas de directos con miniatura, EN VIVO, espectadores, titulo,
 * categoria y avatar. Datos via servidor companion en la LAN (o directo a kick.com).
 * Solo lectura de datos publicos: sin login, sin chat, sin saltar anuncios.
 * No esta afiliado a Kick ni a Nintendo.
 */
#ifndef TV_H
#define TV_H

#include <stddef.h>
#include <gctypes.h>
#include "gfx.h"
#include "auth.h"
#include "i18n.h"

#include "clock_sync.h"

#define TV_VERSION "1.8.7"
#define TV_UA          "Mozilla/5.0 (Nintendo Wii; U; ; 3642; es) AppleWebKit/535.19 (KHTML, like Gecko) KickWii/" TV_VERSION
#define TV_CFG_DIR     "sd:/apps/KickWii/"
#define TV_APP_NAME    "KickWii"
/* fsguard.c */
int fs_dev_mounted(const char *path);
int fs_data_dirs(const char *app, char dirs[2][96], int create);
/* configuracion/sesion/favoritos: SD, USB y por ultimo la NAND (solo el canal WAD, ver nandfs.c) */
int fs_cfg_dirs(const char *app, char dirs[3][96], int create);
/* nandfs.c: canal WAD (Title ID propio); en la NAND solo /title/00010001/<id>/data */
#define TV_TITLE_ID 0x000100014b434b57ULL
int nandfs_init(void);
const char *nandfs_dir(void);
int nandfs_banner_ok(int size);                          /* 1 si banner.bin existe y esta entero */
int nandfs_banner_save(const unsigned char *b, int size);

/* ---- text.c ---- */
int   cp_to_ascii(unsigned cp, char *out);
char *strip_html(const char *html);

/* ---- input.c ---- */
typedef struct { int x, y, valid, virt, idle; u32 held; } in_ptr_t;
extern in_ptr_t in_ptr;
void input_init(void);
void input_shutdown(void);
u32  in_poll(void);
void in_flush(void);                 /* tras una carga bloqueante: ignorar botones hasta soltarlos */
int  in_plus_edge(u32 d);            /* + fresco, confirmado ~90 ms despues; se cancela si llega A */
void in_plus_cancel(void);           /* clips/VOD: no dejar un + pendiente cambiar la vista */
int  in_minus_edge(u32 d);           /* - con la misma ventana de 90 ms y cancelacion por A */
void in_minus_cancel(void);
int  in_key(void);
void in_flush_keys(void);
void in_inject_key(int k);
void in_inject_btn(u32 b);
void in_set_ptr(int x, int y, int valid);
/* interfaz nueva: el IR se perdio apuntando por encima (-1) / por debajo (+1) de la pantalla hace poco; 0 si no */
int in_ptr_edge(void);
void in_hide_ptr(void);
#ifdef AUTOTEST
u32  at_hook(void);
#endif

/* ---- ui.c: paleta estilo kick.com ---- */
#define C_BG      0x0B0E0F
#define C_BG2     0x141517
#define C_PANEL   0x191B1F
#define C_PANEL2  0x24272C
#define C_LINE    0x2F3238
#define C_TEXT    0xFFFFFF
#define C_DIM     0xB0B3B8
#define C_FAINT   0x75787E
#define C_ACCENT  0x53FC18   /* verde Kick */
#define C_ACCENT2 0x3EC60F
#define C_LIVE    0xFF4D4D   /* punto rojo de espectadores */
#define C_OKC     0x53FC18
#define C_WARN    0xFFB23F
#define C_DARK    0x0B0E0F
extern int ui_quit;
typedef struct { u32 down; int consumed; } ui_frame_t;
extern ui_frame_t UI;
void ui_begin(u32 down);
int  ui_hover(int x, int y, int w, int h);
int  ui_click(int x, int y, int w, int h);
enum { BS_NORMAL = 0, BS_ACCENT, BS_GHOST, BS_ICON };
int  ui_button(int x, int y, int w, int h, const char *label, int icon, int style, int focus);
void ui_present(void);
void ui_draw_cursor(void);
void ui_draw_cursor_at(int x, int y);   /* v1.8.2: flecha cacheada (sprite) en esa posicion */
/* v1.8.2: zonas de resalte registradas mientras se dibuja el reproductor (tag: 0 general, 1 banda, 2 chat) */
void ui_hrec_start(int tag);            /* tag < 0: borra todo; si no, borra solo las de ese tag */
void ui_hrec_tag(int tag);
void ui_hrec_stop(void);
void ui_hrec_track(void);               /* la ultima zona cambia con la posicion del puntero (burbuja de la barra) */
int  ui_hrec_changed(int ov, int ox, int oy, int nv, int nx, int ny, int *bx0, int *by0, int *bx1, int *by1);
void ui_set_backdrop(void (*fn)(void));
void ui_backdrop_suspend(int on);
void ui_backdrop(int dim);
void ui_panel(int x, int y, int w, int h, const char *title);
void ui_spinner(int cx, int cy, int r);
int  ui_wrap(const void *font, const char *text, int maxw, char ***lines);
void ui_toast(const char *msg);
void ui_notice(const char *msg);   /* aviso fijo (se dibuja donde el toast cuando no hay toast); NULL lo quita */
void qr_draw(const char *url);          /* mismo renderer que el login QR */
void ui_draw_toast(int ybottom);
int  ui_toast_visible(void);
unsigned ui_toast_sig(void);   /* v1.8.2: cambia cuando cambia lo que dibuja ui_draw_toast */
void ui_overlay_enter(void);  /* pantalla modal (QR, login, voto): el video sigue atras */
void ui_overlay_leave(void);
int  ui_overlay_open(void);
int  ui_overlay_recent(int ms);  /* 1 si un overlay se cerro hace menos de ms */
void ui_cursor_erase(u32 *px);
void ui_logo(int x, int y, int s);
void ui_busy_tick(void);
/* intro.c: pantalla de arranque + musica */
int  intro_run(void);
void intro_music_stop(void);
void intro_music_tick(void);
void sui_busy(const char *title, const char *msg);
void sui_busy_end(void);
u32  sui_list(const char *title, const char *help, char **items, int n, int *sel);
u32  sui_text_view(const char *title, const char *help, const char *text);
void sui_message(const char *title, const char *text);
extern int sui_kb_side;                 /* interfaz nueva: teclado acoplado a la izquierda (Buscar) */
int  sui_kb_side_preview(const char *buf);
extern int sui_kb_side_exit;             /* interfaz nueva: el teclado de Buscar se cerro para ir al contenido (1 puntero+A, 2 cruceta) */
int  ui_hint_bar(const char *const *it, int n);
extern int ui_hint_hot, ui_hint_x0;   /* x0: donde empiezan los botones */   /* el puntero estaba sobre un boton de la barra de ayuda (ultimo dibujo) */
int sui_text_input_ex(const char*,const char*,char*,int,const char*,const char*);
int  sui_text_input(const char *title, const char *hint, char *buf, int max);
int  sui_confirm(const char *title, const char *text);

/* ---- http.c ---- */
typedef struct {
    char  *data;
    size_t len, alloc, cap;
    long   code;
    int    res;
    char   err[256];
} sh_resp_t;
int   sh_net_ready(void);
void  sh_net_retry(void);
int   sh_net_up(void);     /* 1 si la red ya esta lista (no intenta nada) */
void  sh_net_hold(int on);   /* 1: load_live no reintenta la red (arranque sin red) */
int   sh_cfg_read(const char *name, char *buf, int sz);
int   sh_cfg_write(const char *name, const char *value);
char *sh_strdup(const char *s);
char *sh_html_to_text(const char *html);
void  sh_ca_init(void);
void  sh_curl_common(void *curl, char *errbuf);
int   sh_request(const char *method, const char *url, const char *const *headers, const char *body, const char *ua, sh_resp_t *r);
void  sh_resp_free(sh_resp_t *r);
const char *jws(const char *p);
const char *jskip(const char *p);
const char *jget(const char *obj, const char *key);
int         jstr(const char *v, char *out, int outsz);
const char *jpath(const char *obj, const char *path);
const char *jarr_first(const char *arr);
const char *jarr_next(const char *elem);
int         jis_null(const char *v);
long long   jnum(const char *v);
char       *sh_urlencode(const char *s);
int         sh_ok(const sh_resp_t *r);

/* ---- kickapi.c: modelo de datos + backends (companion / directo) ---- */
enum { SRC_KICK = 0 };
typedef struct {
    int  src;
    unsigned long channel_id,chatroom_id,broadcaster_user_id;
    char slug[48];       /* kick.com/<slug> */
    char name[48];       /* nombre visible */
    char title[192];     /* titulo del directo */
    char cat[48];        /* categoria */
    char lang[20];
    char start[24];      /* ISO 8601 (UTC) del inicio */
    char shortn[4];      /* iniciales (sin miniatura) */
    char thumb[768];     /* ruta en el companion (/img?...fmt=rgb) o "" */
    char avatar[768];
    char banner[768];
    char catart[768];
    unsigned long catid; /* id de la categoria en Kick (0 si no se sabe) */
    char bio[256];
    int  viewers;
    int  followers;
    int  verified;
    int  live;           /* 1 en vivo, 0 offline, -1 desconocido */
    int  mature;
    int  gambling;
    int  mock;           /* datos DEMO del companion */
    u32  color;
} kstream_t;
typedef struct { kstream_t *v; int n, cap; } klist_t;
void klist_clear(klist_t *l);
kstream_t *klist_add(klist_t *l);
void kstream_style(kstream_t *s);
int  kick_is_gambling(const char *cat_name, const char *cat_slug);

enum { PM_PROXY = 0, PM_TRANSCODE, PM_DIRECT, PM_N };   /* modo de reproduccion */
const char *pm_name(int i);   /* translated playback-mode name */
extern char k_server[128];      /* "http://192.168.0.10:8787" o "" (= directo a kick.com) */
extern int  k_server_ok;        /* ultimo /wii/health respondio */
extern int  k_play_mode;
extern int  k_lang;             /* indice en k_langs */
extern const char *k_langs[];   /* "es", "all", "en", "pt" */
const char *k_lang_name(int i);   /* stream-language filter name */
void k_lang_default_from_ui(void);
extern int ui_lang_explicit;
extern int  k_nlangs;
extern int  k_show_mature;
extern int  k_chat_font;        /* 0 = pequena, 1 = mediana, 2 = grande */      /* 0 = ocultar +18 y apuestas (por defecto) */
extern int  k_last_mock;        /* la ultima lista vino con datos DEMO */
extern char k_notice[200];
void cfg_load(void);
void cfg_save(void);
int  kw_health(char *err, int esz);
/* lista en vivo (24 por pagina). after = cursor ("" la primera vez; se actualiza). */
int  kw_live(char *after, int asz, klist_t *out, int *more, char *err, int esz);
int sh_request_bg(const char *url,const char *const *headers,sh_resp_t *r,const volatile int *cancel);
int sh_request_bg_m(const char *method,const char *url,const char *const *headers,const char *body,sh_resp_t *r,const volatile int *cancel);
int kw_category_live(unsigned long id,char *after,int asz,klist_t *out,int *more,char *err,int esz);
int  kw_search(const char *q, klist_t *out, char *err, int esz);
/* tira "Eventos" del Inicio: SOLO eventos especiales (como el del tour por Japon), con la misma API publica y sin
 * login de web.kick.com que usan kick.com y la app de Kick para TV/celular: 1) el evento destacado de Kick
 * (/v1/events/featured, el banner especial de la portada), 2) eventos de la categoria Special Events de
 * /v1/events/browse en vivo y 3) proximos. Sin ninguno, la tira no aparece.
 * Cada tarjeta es UN directo concreto: en vivo, el del organizador si esta en vivo; si no, el de mas
 * espectadores solo si se destaca claro (si no, el evento se salta; /v1/events/<id>/streams). Proximos: el
 * canal del organizador. En el kstream_t: name/avatar = streamer, title = titulo del directo (o del evento si
 * es proximo), bio = titulo del evento, banner = banner del evento (JPEG de 400 px), start = inicio (UTC),
 * verified = 1 si es el destacado de Kick. */
#define KEV_MAX 12
#define KEV_OUT 6         /* tarjetas en la tira */
#define KEV_LIVE_TRY 8    /* eventos en vivo a consultar (1 pedido cada uno) */
enum { KEV_LIVE = 1, KEV_PRE = 2 };
typedef struct {
    char id[40], title[96], org[48], org_name[48], org_avatar[200], banner[200], start[24], cat[48];
    unsigned long org_cid;
    int  phase, nlive, views, special, featured;
    char promo[200], poster[200], end[24], lang[8];   /* v1.5: arte 16:9 (tarjeta en vivo), poster 3:4 (proximos), fin, idioma */
    u32  tint;                                        /* palette.accent_promo_poster (0 si no hay) */
    char desc[200];
} kevent_t;
/* datos extra de cada tarjeta de evento (paralelo a ev_live), para el diseno de kick.com/events */
typedef struct {
    char desc[200];      /* descripcion del evento (tarjeta de proximo) */
    char poster[200];    /* poster 3:4 del evento (izquierda de la tarjeta de proximo) */
    char end[24];        /* fin (UTC) para la etiqueta de fechas */
    char lang[8];        /* idioma del evento ("es") */
    u32  tint;
    int  nch;            /* directos/canales participantes */
    char av2[200], av3[200];   /* v1.5: avatares de otros canales participantes (superpuestos en la tarjeta en vivo) */
} kevx_t;
typedef struct { kevent_t v[KEV_MAX]; int n; } kevlist_t;
void tp_note_ptr(void);
int  tp_shutdown(void);                   /* v1.6: salida: frena el reproductor sin esperas ciegas; devuelve hilos sin terminar */
void tp_shutdown_begin(void);            /* v1.6: primer paso de la salida: corta los sockets del video para que los hilos cierren en paralelo */
void sh_net_shutdown(void);               /* v1.6: salida: cierra la red (wiisocket) si ningun hilo la esta usando */   /* v1.6: cuenta movimientos del puntero (registro TIRONES) */
int  kw_events(klist_t *out, char *err, int esz);
int  kw_events_bg(klist_t *out, char *err, int esz, const volatile int *cancel);   /* v1.6: igual que kw_events pero para un hilo (sin in_poll ni espera); NO publica kw_evx */
void kw_events_publish(void);        /* v1.6: copia lo armado por kw_events_bg a kw_evx (hilo principal) */
extern kevx_t kw_evx[KEV_OUT];   /* paralelo a la lista que devuelve kw_events */
/* directos destacados de la portada de Kick (kick.com/stream/featured-livestreams/<idioma>) */
int  kw_featured(klist_t *out, char *err, int esz);
/* 1 = en vivo, 0 = offline, -1 error */
int  kw_channel(const char *slug, kstream_t *s, char *err, int esz);
/* arma la URL de video para el reproductor (y como renovar el token) */
int  kw_play_url(const kstream_t *s, char *url, int usz, char *refresh, int rsz, int *max_h, char *err, int esz);
int  kick_parse_channel(const char *json, kstream_t *info, char *url, int usz);

/* ---- clips del canal (v1.2, solo lectura: no se crean clips) ----
   Kick publica los clips solo en 1080p60 (la Wii no puede); se reproducen con los
   segmentos 360p30 del VOD del mismo directo (mismos numeros de segmento). Solo
   funciona si ese directo sigue entre los ultimos VODs del canal (playable=1). */
typedef struct {
    char id[48], live_id[24];
    char title[160], creator[48], cat[48], created[32];
    char thumb[256], url[200];
    int  views, duration, mature, playable;
} kclip_t;
typedef struct { kclip_t *v; int n, cap; int hidden; char cursor[200]; int more; } kcliplist_t;
void kcliplist_clear(kcliplist_t *l);
/* period: 0 = 24 h, 1 = 7 dias, 2 = 30 dias, 3 = todos. Agrega una pagina (cursor en l). */
int  kw_clips(const char *slug, int period, kcliplist_t *l, char *err, int esz);
/* arma en *pl (malloc) una lista HLS con los segmentos 360p del VOD; dur = segundos del clip */
int  kw_clip_playlist(const char *slug, const kclip_t *c, char **pl, char *err, int esz);

/* ---- VODs (emisiones pasadas) del canal: api/v2 + web.kick.com/api/v1 ---- */
#define KVOD_MAX 24
typedef struct {
    char id[40], title[160], created[32], start[32], thumb[768], src[300];
    int  duration, views, mature, playable, subonly;   /* subonly: v1.7, VOD solo para suscriptores */
} kvod_t;
typedef struct { kvod_t v[KVOD_MAX]; int n, hidden; char slug[48]; unsigned long cid; } kvodlist_t;
/* llena l con las emisiones pasadas (no el directo actual).  >=0 cantidad, -1 error. */
int  kw_vods(const char *slug, kvodlist_t *l, char *err, int esz);
/* elige una variante jugable (360p, si no 160p) y deja su URL absoluta en *url (malloc). */
int  kw_vod_variant(const kvod_t *v, char **url, char *err, int esz);

/* ---- encuesta activa del canal (chat.c; solo lectura, se vota en kick.com) ---- */
#define POLL_MAXC 6
typedef struct { int active; char title[128]; int n; char choice[POLL_MAXC][64]; int votes[POLL_MAXC]; int total; long remain_ms; } kpoll_t;
int  poll_get(kpoll_t *out);   /* 1 si hay una encuesta activa */
int  poll_gen(void);

extern int k_chat_on;
/* badge: 1 moderador, 2 broadcaster, 4 suscriptor, 8 VIP. echo = eco local aun sin id de Kick. */
enum { CB_MOD = 1, CB_OWNER = 2, CB_SUB = 4, CB_VIP = 8 };
/* ne emotes en text[eat[i]..+elen[i]] (texto ":nombre:"), id de Kick (solo digitos, <= 20) en eid.
 * Un mensaje de Kick tiene hasta 500 bytes: text cabe entero (el texto mostrado nunca es mas largo que el crudo)
 * y hay lugar para TC_NEMO emotes con imagen; los de mas se muestran como ":nombre:" (nunca "[emote:ID:nombre]"). */
#define TC_TEXT 512
#define TC_NEMO 40
typedef struct {char name[28],text[TC_TEXT];u32 color;int sys;char id[40];unsigned long uid;int badge,echo;unsigned char ne;unsigned short eat[TC_NEMO],elen[TC_NEMO];char eid[TC_NEMO][24];} tchat_t;
int emote_url(const char *id, char *out, int cap);
void chat_test_inject(void);            /* chat.c */
int chat_rich(const void *font, int x, int y, int maxw, const tchat_t *m, u32 namecol, u32 textcol, int draw);
void chat_start(const kstream_t *s);
void chat_stop(void);
void chat_arm_replay(unsigned long channel_id, const char *start_time, int duration);   /* v1.6: el proximo chat_start() muestra el chat de un VOD (0 = chat en vivo) */
int chat_gen(void);
int chat_get(tchat_t *out,int max);
const char *chat_status(void);
int chat_connected(void);
void chat_notice(const char *text);
int chat_seen_emotes(unsigned long *ids, char (*names)[32], int max);
int chat_my_badges(void);
void emote_display(const char *in, char *out, int cap);
void emote_parse_preview(const char *in, tchat_t *m);
/* account.c */
void chat_forget(const char *id, const char *who);
int emote_pick(const char *slug, char *out, int cap);

/* ---- thumbs.c: miniaturas/avatares RGB del companion, en un hilo aparte ---- */
typedef struct { int w, h; u32 *px; } kimg_t;
/* emote animado reducido al alto del chat. px = n cuadros w*h RGB565, ANIM_KEY = transparente. */
#define ANIM_KEY 0xF81F
typedef struct { int n, w, h, total; u16 *px; u16 *dly; u32 bytes; } kanim_t;
const kimg_t *emote_get_anim(const char *url, const kanim_t **anim); /* tambien devuelve la animacion si hay */
void thumbs_mem(char *out, int cap);
void thumbs_anim_gc(void);
void chat_anim_begin(void);                /* antes de redibujar todo el panel de chat */
void chat_anim_reset(void);
int  chat_anim_due(void);                  /* v1.8.2: 1 si el proximo chat_anim_tick va a dibujar */
int  chat_anim_tick(void);                 /* avanza los emotes animados visibles; filas reescritas */
int  chat_anim_count(void);
void chat_anim_stats(unsigned *rows, unsigned *ticks);
void chat_anim_freeze(int on);             /* v1.3: 1 = emotes animados quietos en su primer cuadro (video sufriendo) */
int  chat_anim_frozen(void);
void chat_set_visible(int v);              /* v1.3: columna del chat a la vista (avisos/encuestas en pausa si no) */
void chat_test_soak(int k);
void chat_test_stuck(void);           /* prueba GUARD_TEST_CHAT */
/* selector de emotes del teclado del chat (emote_ui.c) */
typedef struct { char name[40]; char id[48]; unsigned char group, locked; char note[24]; } emo_item_t;
int emote_grid(const char *title, const emo_item_t *it, int n, const char *const *gname, int ng, int *sel);
int emote_preview_draw(const tchat_t *m, int x, int y, int w);
extern int (*sui_kb_emote_hook)(char *out, int cap);
extern int (*sui_kb_preview)(const char *buf, int x, int y, int w);       /* estado de memoria de imagenes (para logs) */
void thumbs_init(void);
void thumbs_pause(int p);                 /* 1 = no bajar nada (video a pantalla completa) */
const kimg_t *thumb_get(const char *path); /* NULL si todavia no esta; la pide */
const kimg_t *emote_get(const char *url);  /* cola de emotes del chat (tambien durante el video) */
void thumbs_flush(void);                  /* cambia el servidor: vaciar */
extern volatile int in_home_latch;        /* v1.6: HOME consumido por un pedido de red interrumpido; main lo trata como HOME */
void emote_prewarm(void);                 /* v1.6: abre las conexiones de los hilos de imagenes antes de que la grilla las pida */
void thumbs_boost(int on);                /* v1.6: selector de emotes abierto: hilos de imagenes con mas prioridad */
int  thumbs_shutdown(void);               /* v1.6: salida: termina los hilos de imagenes (acotado); devuelve los que no terminaron */
void thumbs_trim(u32 keep_bytes);         /* interfaz nueva: soltar lo que no esta a la vista */
int  thumbs_pending(void);
void thumbs_frame(void);
unsigned thumbs_ready_gen(void);

/* ---- reproductor (tvplayer.c) ---- */
enum { TP_IDLE = 0, TP_CONNECTING, TP_BUFFERING, TP_PLAYING, TP_ERROR, TP_ENDED };
enum { VM_AUTO = 0, VM_AUDIO };
typedef struct {
    int w, h;
    int sw, sh;
    float aspect; /* decoded display aspect, including sample aspect ratio */
    double pts;
    u8 *y, *u, *v;
} tv_pic_t;
void  tp_init(void);
/* interfaz nueva: pausa, volver al vivo, buscar en VOD/clip, calidad */
int    tp_paused(void);
int    tp_waiting(void);       /* abriendo/buscando: aun sin el primer cuadro nuevo (interfaz nueva: indicador sobre el video) */
void   tp_pause(int on);
double tp_live_delay(void);   /* segundos detras del vivo (por pausas) */
void   tp_go_live(void);
double tp_duration(void);     /* clip/VOD: duracion total (0 si no se sabe) */
double tp_position(void);     /* clip/VOD: posicion actual */
void   tp_seek(double t);
void   tp_set_quality(int q); /* 0 automatica, 1 liviana (160p), 2 solo audio */
int    tp_quality(void);
int   tp_play(const char *url, int vmode);
/* clip: lista HLS en memoria (se copia), se corta a los dur_s segundos; termina en TP_ENDED */
int   tp_play_clip(const char *playlist, int dur_s);
/* VOD completo: URL HTTPS de la lista 360p/160p (no mem); clip_mode para empezar de cero y TP_ENDED. */
int   tp_play_vod(const char *variant_url, int dur_s);
int   tp_is_clip(void);
int   tp_is_vod(void);
void  tp_set_limits(int max_h, const char *refresh_api_url);
void  tp_stop(void);
int   tp_state(void);
const char *tp_status(void);
const char *tp_error(void);
void  tp_set_volume(int v);
int   tp_volume(void);
const tv_pic_t *tp_picture(void);
int   tp_has_video(void);
int tp_net_low(void);
int   tp_has_audio(void);
int   tp_vmode(void);
const char *tp_mode_text(void);
void  tp_stats(char *out, int sz);
float tp_audio_level(void);
double tp_fps(void);
int   tp_frames(void);
int   tp_dropped(void);
long long tp_bytes(void);
extern volatile u32 tp_dec_us;

/* ---- video -> pantalla (gfx.c) ---- */
void gfx_video_to_canvas(const tv_pic_t *p, int x, int y, int w, int h, int y0, int y1);
void gfx_ui_cache_rows(int y0, int y1);
void gfx_overlay_canvas_rect(int x, int y, int w, int h);
void gfx_set_overlay(int x, int y, int w, int h);
void gfx_video_mask_snapshot(void);   /* v1.8.2: guarda los huecos del video */
void gfx_video_mask_restore(void);    /* v1.8.2: vuelve a esos huecos */   /* v1.8.2: el proximo gfx_composite copia ese rectangulo de la UI encima del video antes de mostrar */
void gfx_composite(const tv_pic_t *p, int vx, int vy, int vw, int vh, const unsigned char *rowsrc);
extern int gfx_present_count;
int  gfx_widescreen(void);
int gfx_aspect_mode(void);
void gfx_set_aspect(int mode);
int gfx_pointer_x(int x);
int gfx_pointer_y(int y);
#endif
