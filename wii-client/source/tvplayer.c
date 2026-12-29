/*
 * tvplayer.c - reproductor de TV en vivo (HLS) para Wii:
 *   hilo de red    : libcurl (HTTP/HTTPS) baja la lista maestra, elige la variante
 *                    mas liviana, recarga la lista en vivo y baja segmentos MPEG-TS (Kick)
 *                    o fMP4/CMAF (EXT-X-MAP + fragmentos moof/mdat, sin cifrado)
 *   hilo demux     : libavformat (mpegts o mov) lee los segmentos encadenados; el audio AAC
 *                    se decodifica aca mismo (libavcodec) -> 48 kHz estereo -> ASND
 *   hilo de video  : libavcodec H.264 -> cuadros YUV 4:2:0 reducidos a <= 640 px
 *                    con descarte adaptativo (B-frames / solo claves) si la CPU no da
 *   hilo principal : tp_picture() elige el cuadro segun el reloj del audio
 *
 * (arreglo "0 fps despues de un rato" en la Wii real):
 *   - vigilante (wd_tick, desde tp_picture): si no llegan segmentos, el video no avanza,
 *     el audio se queda quieto, no arranca o hubo un error de red, reinicia los hilos desde la
 *     lista maestra (con token renovado en Kick) mostrando "Reconectando..."; tras 2 reintentos
 *     baja a 160p.
 *   - fallos de segmento contados: 3 seguidos -> renovar token / volver a la lista maestra.
 *   - lista "congelada" (sin segmentos nuevos) -> volver a la lista maestra.
 *   - limite de renovaciones por tiempo (antes: 20 por sesion, se agotaba en sesiones largas).
 *   - timeouts por pedido (lista 12 s, segmento 25 s, velocidad minima 4 KB/s en 8 s).
 *   - el decodificador ya no se bloquea si el reloj del audio se para (se descarta el cuadro
 *     mas viejo y se muestra con reloj de pared); prioridad del hilo de video 40 -> 52
 *     (por encima del chat y los avisos).
 *   - registro en sd:/apps/KickWii/log.txt (dlog.c).
 *
 * v1.3 (rendimiento):
 *   - pick_variant lee FRAME-RATE: a igual alto gana <= 30 fps, y un 60 fps pierde contra
 *     cualquier 30 fps de >= 240p (360p60 es el doble de decodificacion que 360p30).
 *   - con el companion, el modo proxy pide una maestra (variants=1) y el directo la maestra
 *     de Kick (master=1): asi fallback_url (160p) existe y la bajada automatica funciona.
 *   - filtro de desbloqueo H.264 apagado (skip_loop_filter) tambien en 360p/270p.
 *   - tras bajar a 160p por red/CPU se queda en 160p aunque se renueve la lista (lowq).
 *
 * v1.8.1 (pausas a cada rato en la Wii real):
 *   - el anillo de audio era de 64 bloques (2,7 s) y estaba casi siempre lleno: era el tope de todo lo que se tenia
 *     por delante (el demux se frena cuando el anillo se llena). Ahora 192 bloques (8,2 s) en MEM2.
 *   - tras quedarse sin audio se reanudaba con solo 8 bloques (0,34 s): el primer bache siguiente lo volvia a cortar.
 *     Ahora reanuda con 2 s y arranca con 1,5 s.
 *   - en vivo se arrancaba 3 segmentos (~6 s) detras del borde: solo 3-4 s de colchon real para la Wi-Fi de la Wii.
 *     Con segmentos cortos (td <= 4 s, Kick usa 2 s) ahora arranca 5 segmentos detras (~10 s).
 *   - (primer intento, revertido tras la prueba A/B) prioridades: la red (50) y el demux/audio (54) estaban por DEBAJO del decodificador de video (56) y del hilo de
 *     puntos del canal (60, un apreton TLS completo cada 50 s). En la Wii real el H.264 se come casi toda la CPU, asi
 *     que la descarga TLS y el audio se quedaban con migas: el segmento llegaba tarde y el audio se cortaba.
 *     Se probo red 59 > demux/audio 58 > video 56 y dejaba al H.264 sin turno al arrancar: queda red 50 / demux 54 /
 *     video 56 y el hilo de puntos baja de 60 a 55 (debajo del video, ya no le gana a nadie del reproductor).
 *   - voice_cb respeta el colchon de reanudacion (antes reanudaba con 1 bloque); el vigilante cuenta desde que arranca.
 *   - listas de segmentos (seg_dur/seg_uri/seg_map, 256 KB) movidas de la .bss de MEM1 a MEM2.
 *
 * v1.8.4 (que el directo no se pare a cada rato):
 *   - anillo de audio 192 -> 320 bloques (8,2 s -> 13,7 s) en MEM2 (+1 MB de MEM2, nada de MEM1).
 *   - arranque con ~3 s de audio (antes 1,5 s); tras un corte se reanuda con ~3 s, y si los cortes se repiten en menos
 *     de 30 s el colchon sube a 4, 5 y 6 s; si en 8 s no se junta, reanuda con lo que haya (live_buf.c).
 *   - en vivo la cola de segmentos comprimidos guarda hasta 12 segmentos de 2 s (~24 s; antes 3 = ~6 s), mismo tope de 8 MB.
 *   - en vivo se arranca 8 segmentos de 2 s detras del borde (~16 s; antes 5 = ~10 s).
 *   - un segmento que falla por red se reintenta hasta 4 veces antes de saltearlo (antes 2).
 *   - prioridades adaptativas: normales (video 56 > demux 54 > red 50) con el colchon sano; si el audio por delante baja
 *     de ~4 s o se corto, red 58 / demux 57 pasan por encima del video hasta recuperar ~7 s.
 *   - puntos del canal: prioridad 55 -> 46 (estaba por encima de la red y del demux/audio desde que v1.8.1 volvio a 50/54).
 *   - cola de paquetes de video 720 -> 1200 (para los 13,7 s de audio por delante a 60 fps).
 *   - conversor de audio que se rearma si cambian canales o frecuencia (aud_conv.c, de TwitchWii 5f7e1d9).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <malloc.h>
#include <unistd.h>
#include <math.h>
#include <gccore.h>
#include <ogc/lwp.h>
#include <ogc/mutex.h>
#include <ogc/lwp_watchdog.h>
#include <asndlib.h>
#include <curl/curl.h>
#include <sys/socket.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
#include "tv.h"
#include "guard.h"
#include "dlog.h"
#include "mem2.h"
#include "aud_conv.h"
#include "live_buf.h"

/* ------------------------------------------------------------------ audio */
#define NBLK_MAX  320                     /* v1.8.4: 13,7 s (v1.8.1: 192 = 8,2 s; antes 64 = 2,7 s), los bloques van en MEM2 */
#define NBLK_MIN  64                      /* sin MEM2: como antes, desde el heap */
#define BLKFR     2048                    /* 42.7 ms por bloque */
#define BLKBYTES  (BLKFR * 4)
#define START_BLK LB_START_BLK            /* v1.8.4: ~3 s antes de empezar (v1.8.1: 36 = 1,5 s) */
#define REBUF_BLK LB_REBUF_BASE           /* v1.8.4: ~3 s antes de reanudar, hasta ~6 s si los cortes se repiten (v1.8.1: 47 = 2 s) */
#define SQ_BYTES_MAX (8 * 1024 * 1024)    /* tope en bytes de la cola de segmentos comprimidos (igual que antes) */
enum { B_FREE = 0, B_FULL, B_QUEUED };
static int NBLK = NBLK_MIN;               /* bloques en uso (NBLK_MAX si hubo MEM2) */
static int ring_mem2 = 0;
static short *blk[NBLK_MAX];
static double blk_pts[NBLK_MAX];
static volatile int blk_state[NBLK_MAX];
static volatile int play_next = 0, voice_on = 0, starved = 0, st_starve = 0, st_rebuf = 0;
/* v1.8.4: colchon de reanudacion adaptativo */
static volatile int rebuf_tgt = LB_REBUF_BASE;     /* bloques a juntar antes de reanudar tras el corte actual */
static volatile u64 starve_t0 = 0;                 /* cuando empezo el corte actual */
static u64 last_starve_ms = 0; static int starve_streak = 0;
static volatile int prio_boost = 0;                /* red/demux por encima del video mientras el colchon esta bajo */
static volatile int guard_low = 0;                 /* el vigilante del hilo principal bajo las prioridades */
#define REBUF_GIVEUP_MS 5000                       /* v1.8.7: si el colchon no se llena en 5 s, reanudar con lo que haya */
static inline u64 rd_u64(const volatile u64 *p) { u32 l = IRQ_Disable(); u64 v = *p; IRQ_Restore(l); return v; }
static inline void wr_u64(volatile u64 *p, u64 v) { u32 l = IRQ_Disable(); *p = v; IRQ_Restore(l); }
static int wr_blk = 0, wr_fill = 0;
static volatile double clk_pts = 0;
static volatile u64 clk_t0 = 0;
static volatile int clk_valid = 0;
static int volume = 220;
static volatile float alevel = 0;
static volatile int blk_peak[NBLK_MAX];

/* ------------------------------------------------------------------ estado */
static volatile int pstate = TP_IDLE, abort_req = 0, net_eof = 0;
static int cur_vmode = VM_AUTO;
static char perr[256] = "", pstatus[96] = "";
static char purl[4096];
static lwp_t th_net = LWP_THREAD_NULL, th_dmx = LWP_THREAD_NULL, th_vid = LWP_THREAD_NULL;
static mutex_t mtx;
static volatile long long net_bytes = 0;
static volatile int has_audio = 0, has_video = 0, stream_w = 0, stream_h = 0;
static volatile int nframes = 0, ndropped = 0, nshown = 0;
static volatile int wait_pic = 0;   /* abriendo / buscando: todavia no se mostro un cuadro nuevo */
static u64 wait_t = 0;               /* cuando empezo esa espera */
volatile u32 tp_dec_us = 0;
static double fps_val = 0;
static int fps_cnt = 0; static u64 fps_t = 0;
static char variant_info[64] = "";
static int sd_stream = 1;
/* Kick: limite de variante y refresco del token */
/* clip (v1.2): lista HLS en memoria, sin vigilante de "en vivo", termina en TP_ENDED */
static char *clip_pl = NULL; static char clip_src[400]; static int keep_clip = 0; static int clip_mode = 0, clip_dur = 0, vod_mode = 0; static double clip_c0 = -1;
int tp_is_clip(void) { return clip_mode; }
/* interfaz nueva: pausa (vivo y clip/VOD), volver al vivo, y en clip/VOD buscar en toda la duracion.
   Sin DVR: en pausa los hilos se frenan y solo queda lo que ya estaba en las colas (unos segundos);
   buscar reinicia los hilos desde el segmento que contiene el punto pedido y descarta hasta ese
   punto, asi que no depende de la memoria. */
static volatile int paused = 0, pause_seen = 0;
static double pause_clk = 0; static int pause_clk_ok = 0;
static u64 pause_t0 = 0, unpause_t = 0;
static double live_delay = 0;
static volatile double seek_target = -1, seek_disp = -1, seek_base = 0, skip_rel = 0;
static volatile double pts_first = 0; static volatile int pts_first_ok = 0;
static volatile double vod_total = 0;
#define KSEG_MAX 16384   /* VODs largos de Kick: 8 h = ~3000 segmentos de 10 s (antes se cortaba en 2048) */
static double seg_dur[KSEG_MAX] KW_MEM2_BSS("tp_segdur");   /* v1.8.1: 128 KB fuera de MEM1 */
int tp_is_vod(void) { return vod_mode; }
static int lim_h = 0;                 /* 0 = sin limite (comportamiento TV Gratis) */
static char refresh_api[200] = "";
static char fallback_url[4096] = "";   /* variante mas liviana (160p) para bajar si la red no da */
static int cur_h = 0, fallback_h = 0;
static volatile int n_refresh = 0, n_downgrade = 0;
static long last_code = 0;
static volatile int force_refresh = 0;
static volatile u64 last_pic_call = 0;  /* la UI esta mostrando video (no hay un menu abierto) */
void tp_force_refresh(void) { force_refresh = 1; }   /* pruebas: simula token vencido */
static volatile int force_reinit = 0;
void tp_force_reinit(void) { force_reinit = 1; }     /* pruebas: simula un init fMP4 distinto (anuncio) */

/* ------------------------------------------------------------------ vigilante */
static volatile int net_done = 1, dmx_done = 1, vid_done = 1;
static volatile u64 last_seg_t = 0, last_show_t = 0, play_t0 = 0;
static volatile int n_seg_ok = 0, n_seg_fail = 0, fatal_err = 0, lowq = 0;
static volatile u32 last_seg_ms = 0;
static volatile u64 last_rx_t = 0;
static volatile long long cur_seq = -1;
static int n_restart = 0, restart_streak = 0, wd_phase = 0;
static u64 wd_t = 0, err_t = 0; static volatile u64 last_clk_move = 0; static u64 wd_log_t = 0, restart_ok_t = 0;
static double last_clk_val = -1;
static u64 refresh_hist[6];
static int refresh_hist_n = 0;
static int start_threads(void);
#define FATAL(...) do { snprintf(perr, sizeof(perr), __VA_ARGS__); fatal_err = 1; } while (0)

/* ------------------------------------------------------------------ cola de segmentos */
typedef struct seg { unsigned char *d; int n; struct seg *next; } seg_t;   /* n == 0: marca "nuevo init fMP4" */
static volatile int reopen_req = 0;     /* el demuxer tiene que reabrirse (cambio el init fMP4, p. ej. anuncio) */
static volatile int vgen = 0;           /* generacion de parametros de video (cambia al reabrir) */
static seg_t *sq_head = NULL, *sq_tail = NULL;
/* v1.8.7: pool de buffers de segmentos reciclados (portado de TwitchWii r19: evita fragmentar el heap con 200KB-1MB cada 2 s) */
#define SP_HDR 32
#define SP_KEEP 9
#define SP_MIN (256 * 1024)
#define SP_GRAN (64 * 1024)
#define SP_MAX_BYTES (3 * 1024 * 1024)
static unsigned char *sp_fl[SP_KEEP]; static int sp_nf = 0;
static size_t sp_bytes = 0;
static mutex_t sp_mtx;
static size_t sp_cap(const unsigned char *d) { return *(const u32 *)(d - SP_HDR); }
static void sp_drain(void) {
    LWP_MutexLock(sp_mtx);
    while (sp_nf > 0) { unsigned char *d = sp_fl[--sp_nf]; free(d - SP_HDR); }
    sp_bytes = 0;
    LWP_MutexUnlock(sp_mtx);
}
static unsigned char *sp_alloc(size_t need) {
    size_t cap = need < SP_MIN ? SP_MIN : (need + SP_GRAN - 1) / SP_GRAN * SP_GRAN;
    int i, best = -1; unsigned char *d = NULL;
    LWP_MutexLock(sp_mtx);
    for (i = 0; i < sp_nf; i++) if (sp_cap(sp_fl[i]) >= need && (best < 0 || sp_cap(sp_fl[i]) < sp_cap(sp_fl[best]))) best = i;
    if (best >= 0) { d = sp_fl[best]; sp_bytes -= sp_cap(d); sp_fl[best] = sp_fl[--sp_nf]; }
    LWP_MutexUnlock(sp_mtx);
    if (d) return d;
    unsigned char *b = memalign(32, cap + SP_HDR);
    if (!b) {
        sp_drain();
        b = memalign(32, cap + SP_HDR);
        if (!b) return NULL;
    }
    *(u32 *)b = (u32)cap;
    return b + SP_HDR;
}
static void sp_free(unsigned char *d) {
    unsigned char *victim = d; int i, lg = 0; size_t cap;
    if (!d) return;
    cap = sp_cap(d);
    if (cap > SP_MAX_BYTES) { free(d - SP_HDR); return; }
    LWP_MutexLock(sp_mtx);
    if (sp_nf < SP_KEEP && sp_bytes + cap <= SP_MAX_BYTES) {
        sp_fl[sp_nf++] = d; sp_bytes += cap; victim = NULL;
    } else if (sp_nf > 0) {
        for (i = 1; i < sp_nf; i++) if (sp_cap(sp_fl[i]) > sp_cap(sp_fl[lg])) lg = i;
        size_t lcap = sp_cap(sp_fl[lg]);
        if (lcap > cap && sp_bytes - lcap + cap <= SP_MAX_BYTES) {
            victim = sp_fl[lg]; sp_fl[lg] = d; sp_bytes = sp_bytes - lcap + cap;
        }
    }
    LWP_MutexUnlock(sp_mtx);
    if (victim) free(victim - SP_HDR);
}
static volatile int sq_bytes = 0, sq_count = 0;
static seg_t *rd_seg = NULL; static int rd_pos = 0;

static void sq_push(unsigned char *d, int n) {
    seg_t *s = malloc(sizeof(seg_t));
    if (!s) { sp_free(d); return; }
    s->d = d; s->n = n; s->next = NULL;
    LWP_MutexLock(mtx);
    if (sq_tail) sq_tail->next = s; else sq_head = s;
    sq_tail = s; sq_bytes += n; sq_count++;
    LWP_MutexUnlock(mtx);
}
static seg_t *sq_pop(void) {
    seg_t *s;
    LWP_MutexLock(mtx);
    s = sq_head;
    if (s) { sq_head = s->next; if (!sq_head) sq_tail = NULL; sq_bytes -= s->n; sq_count--; }
    LWP_MutexUnlock(mtx);
    return s;
}
/* v1.8.4 (nota del tester): esperar antes de encolar 'add' bytes hasta que entren sin pasar SQ_BYTES_MAX (8 MB).
 * Antes se esperaba solo mientras sq_bytes > SQ_BYTES_MAX, asi que el proximo segmento podia pasar el tope en hasta un
 * segmento (~9,7 MB). Si la cola esta vacia se deja entrar igual: un unico segmento mas grande que el tope no puede
 * quedar esperando para siempre (nadie lo consumiria). */
static void sq_wait_room(int add) {
    while (!abort_req && sq_count > 0 && sq_bytes + add > SQ_BYTES_MAX) usleep(20000);
}
static void sq_clear(void) {
    seg_t *s;
    while ((s = sq_pop())) { sp_free(s->d); free(s); }
    if (rd_seg) { sp_free(rd_seg->d); free(rd_seg); rd_seg = NULL; }
    rd_pos = 0;
}

/* ------------------------------------------------------------------ cola de paquetes de video */
#define VQ_MAX 1200  /* v1.8.4: con 13,7 s de audio por delante el demux adelanta ~13,7 s de video (60 fps = ~820 paquetes);
                      * v1.8.1: 720 para 8 s. El tope de 5 MB de vq_bytes sigue igual. */
static AVPacket *vq[VQ_MAX];
static volatile int vq_r = 0, vq_w = 0, vq_bytes = 0;
static int vq_needkey = 0;
static AVCodecParameters *vpar = NULL;
static AVRational vtb;
static int vq_count(void) { return (vq_w - vq_r + VQ_MAX) % VQ_MAX; }

/* ------------------------------------------------------------------ cuadros de salida */
#ifndef NPIC
#define NPIC 4
#endif
/* prioridades de los hilos del reproductor (libogc: mayor = mas prioridad; el hilo principal es 64) */
/* v1.6 (tirones): antes red 72 / demux 70 / video 52, o sea por ENCIMA del hilo principal (64) la descarga TLS de cada
 * segmento y el demux/audio frenaban la interfaz y el decodificador durante decenas o cientos de ms (tironeo cada
 * ~2-4 s). Ahora el principal (dibujo + presentar cuadros) manda, despues el decodificador de video, despues demux/audio
 * y por ultimo la red. En la medicion en Dolphin: cuadros con tiron 61 -> 1 y cuadros tarde 33 -> 0 en 260 s. */
/* (historial, primer intento de v1.8.1, revertido) con la red y el demux/audio por debajo del decodificador, cuando el H.264 ocupa toda
 * la CPU (360p en la Wii real) la descarga TLS y la decodificacion AAC se quedaban sin turno: el segmento llegaba tarde,
 * el anillo de audio se vaciaba y el video se congelaba ("se pausa a cada rato"). La red casi siempre esta dormida en
 * recv() (unos ms de CPU por segmento) y el audio es el reloj maestro (no se puede descartar; el video si, con su
 * descarte adaptativo), asi que ahora van por encima del video. Todos siguen por debajo del principal (64), asi que no
 * vuelve el problema de v1.6 (red 72 / demux 70 por encima de la interfaz). */
/* v1.8.1 (prueba A/B de Wiibot Tester): red 59 / demux 58 por encima del video dejaban al H.264 sin turno al arrancar
 * (decod 0 con 150-240 paquetes en cola -> reinicios "video congelado"). Se vuelve a red 50 / demux 54 / video 56; lo que
 * le quitaba la CPU al reproductor era el hilo de puntos (60), que ahora esta en 55, debajo del video. */
#ifndef PRIO_NET
#define PRIO_NET 50
#define PRIO_DMX 54
#define PRIO_VID 56
#endif
#define PIC_MAXW 640
#define PIC_MAXH 480
enum { P_FREE = 0, P_WRITING, P_READY, P_CUR };
static tv_pic_t pics[NPIC];
static volatile int pic_state[NPIC];
static int cur_pic = -1;
static double anchor_pts = 0; static u64 anchor_t = 0; static int anchor_ok = 0;

/* ================================================================== DSP */
static int full_blocks(void);
/* v1.8.1: colchon para reanudar tras quedarse sin audio. Nunca mas que lo que entra en el anillo (con el anillo chico de
   64 bloques del heap tambien se puede alcanzar) y sin esperar nada si ya no llegan datos (fin, parada). */
static int start_target(void) {
    return lb_start_target(NBLK);
}
static int rebuf_target(void) {
    int t = rebuf_tgt;
    if (t > NBLK - 4) t = NBLK - 4;
    if (t < 1) t = 1;
    return t;
}
/* v1.8.4: empieza un corte por falta de audio: si el anterior fue hace menos de 30 s, se pide 1 s mas de colchon
   (3 -> 4 -> 5 -> 6 s) para no volver a cortar enseguida. */
static void starve_begin(void) {
    u64 now = gettime();
    unsigned long now_ms = (unsigned long)ticks_to_millisecs(now);
    rebuf_tgt = lb_rebuf_target(now_ms, rd_u64(&last_starve_ms), &starve_streak, NBLK, 30000);
    wr_u64(&last_starve_ms, now_ms ? now_ms : 1);
    wr_u64(&starve_t0, now);
}
static int rebuf_ready(void) {
    int fb = full_blocks();
    if (net_eof || abort_req) return 1;
    if (fb >= rebuf_target()) return 1;
    /* v1.8.4: si en 8 s no se junta el colchon, reanudar con lo que haya (nunca quedarse mudo esperando) */
    { u64 st0 = rd_u64(&starve_t0); if (st0 && lb_rebuf_giveup(fb, (unsigned long)ticks_to_millisecs(gettime() - st0), REBUF_GIVEUP_MS, 0)) return 1; }
    return 0;
}
static void prio_adapt(void);
static void voice_cb(s32 v) {
    int k = play_next;
    (void)v;
    if (!voice_on) return;
    if (blk_state[k] == B_FULL) {
        /* asndlib llama a esto en cada interrupcion del DMA: sin esta espera se reanudaba con 1 bloque (43 ms) */
        if (starved && !rebuf_ready()) return;
        if (ASND_AddVoice(0, blk[k], BLKBYTES) == SND_OK) {
            if (starved) st_rebuf++;
            int prev = (k + NBLK - 1) % NBLK, done = (k + NBLK - 2) % NBLK;
            blk_state[k] = B_QUEUED;
            if (blk_state[done] == B_QUEUED) blk_state[done] = B_FREE;
            { u32 l = IRQ_Disable(); clk_pts = blk_pts[prev]; clk_t0 = gettime(); clk_valid = 1; IRQ_Restore(l); }
            alevel = blk_peak[prev] / 32768.0f;
            play_next = (k + 1) % NBLK;
            starved = 0;
        }
    } else {
        if (!starved) { st_starve++; starved = 1; starve_begin(); }
    }
}

static void voice_start(void) {
    int k = play_next;
    if (blk_state[k] != B_FULL) return;
    blk_state[k] = B_QUEUED;
    play_next = (k + 1) % NBLK;
    starved = 0;
    voice_on = 1;
    { u32 l = IRQ_Disable(); clk_pts = blk_pts[k]; clk_t0 = gettime(); clk_valid = 1; IRQ_Restore(l); }
    ASND_SetVoice(0, VOICE_STEREO_16BIT, 48000, 0, blk[k], BLKBYTES, volume, volume, voice_cb);
}

static void voice_reset(void) {
    int i;
    voice_on = 0;
    ASND_StopVoice(0);
    for (i = 0; i < NBLK; i++) blk_state[i] = B_FREE;
    play_next = 0; wr_blk = 0; wr_fill = 0; starved = 0; clk_valid = 0; alevel = 0;
    wr_u64(&starve_t0, 0); rebuf_tgt = LB_REBUF_BASE;
}

static int full_blocks(void) {
    int i, n = 0;
    for (i = 0; i < NBLK; i++) if (blk_state[i] == B_FULL) n++;
    return n;
}

static double tp_clock(int *valid) {
    if (paused) { *valid = pause_clk_ok; return pause_clk; }
    if (has_audio) {
        if (!clk_valid) { *valid = 0; return 0; }
        u64 c0; double cp;
        { u32 l = IRQ_Disable(); c0 = clk_t0; cp = clk_pts; IRQ_Restore(l); }   /* v1.8.7 r3: clk_t0/clk_pts los escribe la interrupcion de audio */
        double e = ticks_to_microsecs(gettime() - c0) / 1e6;
        if (e > BLKFR / 48000.0 * 1.5) e = BLKFR / 48000.0 * 1.5;
        *valid = 1;
        return cp + e;
    }
    if (!anchor_ok) { *valid = 0; return 0; }
    *valid = 1;
    u64 a0; double ap;
    { u32 l = IRQ_Disable(); a0 = anchor_t; ap = anchor_pts; IRQ_Restore(l); }
    return ap + ticks_to_microsecs(gettime() - a0) / 1e6;
}

void tp_init(void) {
    int i;
    ASND_Init();
    ASND_Pause(0);
    LWP_MutexInit(&mtx, false);
    LWP_MutexInit(&sp_mtx, false);
    {   /* v1.8.1: anillo de audio grande en MEM2 (1,5 MB; nada de MEM1). Sin MEM2: 64 bloques del heap como antes. */
        u8 *ring = kickwii_mem2_alloc(NBLK_MAX * BLKBYTES, 32);
        if (ring) {
            NBLK = NBLK_MAX;
            for (i = 0; i < NBLK; i++) blk[i] = (short *)(ring + i * BLKBYTES);
        } else {
            NBLK = NBLK_MIN;
            for (i = 0; i < NBLK; i++) { blk[i] = memalign(32, BLKBYTES); memset(blk[i], 0, BLKBYTES); }
        }
        ring_mem2 = ring != NULL;   /* el log todavia no esta abierto aca: se anota en tp_play() */
    }
    for (i = 0; i < NPIC; i++) {
        pics[i].y = memalign(32, PIC_MAXW * PIC_MAXH);
        pics[i].u = memalign(32, PIC_MAXW * PIC_MAXH / 4);
        pics[i].v = memalign(32, PIC_MAXW * PIC_MAXH / 4);
        pic_state[i] = P_FREE;
    }
    av_log_set_level(AV_LOG_QUIET);
}

/* v1.8.1: al pasar a reproduciendo, el vigilante cuenta desde aca (un arranque lento no es "video congelado") */
static void go_playing(void) {
    if (pstate != TP_PLAYING) { u64 n = gettime(); wr_u64(&last_show_t, n); wr_u64(&last_clk_move, n); }
    pstate = TP_PLAYING;
}

/* v1.8.7: revisar arranque y reanudacion desde push_pcm Y desde io_read (antes si dmx_thread esperaba un segmento
   con < rebuf_target bloques, nunca vencia REBUF_GIVEUP_MS y el audio quedaba mudo hasta que el vigilante reiniciaba) */
static void audio_check_start_resume(void) {
    int fb = full_blocks();
    if (!voice_on && !paused && fb >= start_target()) { voice_start(); go_playing(); }
    else if (voice_on && starved && fb > 0 && rebuf_ready()) {
        u32 lvl = IRQ_Disable();
        if (voice_on && starved) {
            int i2;
            st_rebuf++;
            ASND_StopVoice(0);
            for (i2 = 0; i2 < NBLK; i2++) if (blk_state[i2] == B_QUEUED) blk_state[i2] = B_FREE;
            while (blk_state[play_next] != B_FULL) play_next = (play_next + 1) % NBLK;
            voice_start();
        }
        IRQ_Restore(lvl);
        go_playing();
    }
}

/* bloquea mientras el anillo esta lleno */
static void push_pcm(const short *p, int frames, double pts) {
    while (frames > 0 && !abort_req) {
        if (blk_state[wr_blk] != B_FREE) {
            if (!voice_on && !paused && full_blocks() >= start_target()) voice_start();
            usleep(6000); continue;
        }
        if (wr_fill == 0) { blk_pts[wr_blk] = pts; blk_peak[wr_blk] = 0; }
        int take = BLKFR - wr_fill, i, pk = blk_peak[wr_blk];
        if (take > frames) take = frames;
        memcpy(blk[wr_blk] + wr_fill * 2, p, take * 4);
        for (i = 0; i < take * 2; i += 8) { int a = p[i] < 0 ? -p[i] : p[i]; if (a > pk) pk = a; }
        blk_peak[wr_blk] = pk;
        wr_fill += take; p += take * 2; frames -= take; pts += take / 48000.0;
        if (wr_fill == BLKFR) {
            DCFlushRange(blk[wr_blk], BLKBYTES);
            blk_state[wr_blk] = B_FULL;
            wr_blk = (wr_blk + 1) % NBLK;
            wr_fill = 0;
            audio_check_start_resume();
        }
    }
}

/* ================================================================== red / HLS */
typedef struct { unsigned char *d; size_t n, cap, max; int pool; CURL *h; } mem_t;  /* pool: 0 malloc, 1 sp_* seg, 2 lst_buf */
static unsigned char *lst_buf = NULL; static size_t lst_cap = 0;
static CURL *nc = NULL, *nc_list = NULL;
/* v1.8.7: timeouts rapidos y realistas para Wi-Fi de Wii (antes 12s lista / 25s seg / 8s low-speed -> vaciaban el buffer) */
#define LIST_TMO_LIVE_MS 5000L
#define LIST_TMO_LOW_MS  3000L
#define SEG_TTFB_LIVE_MS 6000u   /* TCP + TLS + TTFB antes del primer byte */
#define SEG_IDLE_LIVE_MS 4000u   /* sin bytes una vez iniciada la descarga */
static volatile u64 xfer_t0 = 0, xfer_dl = 0;
static volatile long xfer_tmo = 0;
static volatile int xfer_seg_live = 0;
static size_t mem_wr(char *p, size_t s, size_t m, void *u) {
    mem_t *b = u; size_t n = s * m;
    if (abort_req) return 0;
    if (!b->cap) {
        curl_off_t cl = -1;
        curl_easy_getinfo(b->h ? b->h : nc, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl);
        size_t want = (cl > 0 && (size_t)cl + 1 <= b->max) ? (size_t)cl + 1 + 4096 : 0;
        if (b->pool == 1) { b->d = sp_alloc(want ? want : SP_MIN); if (b->d) b->cap = sp_cap(b->d); }
        else if (b->pool == 2) { if (!want || want < 64 * 1024) want = 64 * 1024; b->d = malloc(want); if (b->d) b->cap = want; }
        else if (want) { b->d = malloc(want); if (b->d) b->cap = want; }
    }
    if (b->n + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 256 * 1024;
        while (ncap < b->n + n + 1) ncap *= 2;
        if (ncap > b->max) ncap = b->max;
        if (b->n + n + 1 > ncap) return 0;
        unsigned char *nd;
        if (b->pool == 1) {
            nd = sp_alloc(ncap);
            if (!nd) return 0;
            if (b->d) { memcpy(nd, b->d, b->n); sp_free(b->d); }
            ncap = sp_cap(nd);
        } else {
            nd = realloc(b->d, ncap);
            if (!nd) return 0;
        }
        b->d = nd; b->cap = ncap;
    }
    memcpy(b->d + b->n, p, n); b->n += n; b->d[b->n] = 0;
    { u32 l = IRQ_Disable(); net_bytes += n; IRQ_Restore(l); } wr_u64(&last_rx_t, gettime());
    return n;
}
static int net_prog(void *c, curl_off_t a, curl_off_t b, curl_off_t d, curl_off_t e) {
    (void)c; (void)a; (void)b; (void)d; (void)e;
    if (abort_req) return 1;
    u64 now = gettime();
    u64 dl = rd_u64(&xfer_dl);
    if (dl && now > dl) return 1;
    if (xfer_seg_live) {
        u64 x0 = rd_u64(&xfer_t0), rx = rd_u64(&last_rx_t);
        u32 lim = (rx > x0) ? SEG_IDLE_LIVE_MS : SEG_TTFB_LIVE_MS;
        u64 ref = (rx > x0) ? rx : x0;
        if (ref && now > ref && ticks_to_millisecs(now - ref) > lim) return 1;
    }
    return 0;
}

/* sockets del hilo de red, separados por handle (nc_list para listas, nc para segmentos) para no matar keep-alive sano */
#define NSOCK 16
#define LFD 8
static volatile int socks[NSOCK] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
static volatile int list_fd[LFD] = { -1, -1, -1, -1, -1, -1, -1, -1 };
static volatile int seg_fd[LFD]  = { -1, -1, -1, -1, -1, -1, -1, -1 };
static int n_sock_kill = 0;
static curl_socket_t open_sock(void *cl, curlsocktype purpose, struct curl_sockaddr *a) {
    int i; curl_socket_t fd;
    (void)purpose;
    fd = socket(a->family, a->socktype, a->protocol);
    if (fd >= 0) {
        for (i = 0; i < NSOCK; i++) if (socks[i] < 0) { socks[i] = fd; break; }
        volatile int *arr = cl ? list_fd : seg_fd;
        for (i = 0; i < LFD; i++) if (arr[i] < 0) { arr[i] = fd; break; }
    }
    return fd;
}
static int close_sock(void *cl, curl_socket_t fd) {
    int i; (void)cl;
    for (i = 0; i < NSOCK; i++) if (socks[i] == fd) socks[i] = -1;
    for (i = 0; i < LFD; i++) { if (list_fd[i] == fd) list_fd[i] = -1; if (seg_fd[i] == fd) seg_fd[i] = -1; }
    return close(fd);
}
static void kill_socks(const char *why) {
    int i, n = 0;
    for (i = 0; i < NSOCK; i++) if (socks[i] >= 0) { shutdown(socks[i], SHUT_RDWR); n++; }
    n_sock_kill++;
    dlog("red: corto %d socket(s) del video (%s)", n, why);
}
static void kill_list_socks(const char *why) {
    int i, n = 0;
    for (i = 0; i < LFD; i++) if (list_fd[i] >= 0) { shutdown(list_fd[i], SHUT_RDWR); n++; }
    if (!n) { kill_socks(why); return; }
    n_sock_kill++;
    dlog("red: corto %d socket(s) de lista (%s)", n, why);
}
static void kill_seg_socks(const char *why) {
    int i, n = 0;
    for (i = 0; i < LFD; i++) if (seg_fd[i] >= 0) { shutdown(seg_fd[i], SHUT_RDWR); n++; }
    if (!n) { kill_socks(why); return; }
    n_sock_kill++;
    dlog("red: corto %d socket(s) de segmento (%s)", n, why);
}

static char eff_url[4096];
static int fetch_x(const char *url, mem_t *m, size_t max, long tmo_ms, int pool) {
    char errbuf[CURL_ERROR_SIZE] = "";
    long code = 0; char *eu = NULL;
    CURL *h = (pool == 2 && nc_list) ? nc_list : nc;
    m->d = NULL; m->n = 0; m->cap = 0; m->max = max; m->pool = pool; m->h = h;
    if (pool == 2) { m->d = lst_buf; m->cap = lst_cap; }
    long tmo = tmo_ms > 0 ? (tmo_ms + 999) / 1000 : 0;
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, tmo_ms);
    curl_easy_setopt(h, CURLOPT_URL, url);
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, m);
    u64 now = gettime();
    xfer_tmo = tmo;
    wr_u64(&xfer_t0, now); wr_u64(&last_rx_t, now);
    wr_u64(&xfer_dl, (pool == 2 && !clip_mode && tmo_ms > 0) ? now + millisecs_to_ticks(tmo_ms) : 0);
    xfer_seg_live = (pool == 1 && !clip_mode);
    CURLcode r = curl_easy_perform(h);
    wr_u64(&xfer_t0, 0); wr_u64(&xfer_dl, 0); xfer_seg_live = 0;
    if (pool == 2) { lst_buf = m->d; lst_cap = m->cap; }
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
    last_code = code;
    curl_easy_getinfo(h, CURLINFO_EFFECTIVE_URL, &eu);
    snprintf(eff_url, sizeof(eff_url), "%s", eu ? eu : url);
    if (r != CURLE_OK || code < 200 || code >= 300 || !m->n) {
        if (!abort_req) {
            if (r != CURLE_OK) snprintf(perr, sizeof(perr), T("Red: %s %s"), curl_easy_strerror(r), errbuf);
            else snprintf(perr, sizeof(perr), T("El servidor respondio HTTP %ld"), code);
            char h[96]; dlog_host(url, h, sizeof(h));
            dlog("red: fallo %s curl=%d http=%ld bytes=%u %s", h, (int)r, code, (unsigned)m->n, r != CURLE_OK ? curl_easy_strerror(r) : "");
        }
        if (pool == 1) sp_free(m->d); else if (pool == 0) free(m->d);
        m->d = NULL; m->n = 0;
        return 0;
    }
    if (pstate != TP_ERROR) perr[0] = 0;
    return 1;
}
static int fetch_t(const char *url, mem_t *m, size_t max, long tmo) { return fetch_x(url, m, max, tmo * 1000L, 0); }
static long list_tmo_live(void) {
    if ((has_audio && full_blocks() < 70) || (has_video && vq_count() < 90)) return LIST_TMO_LOW_MS;
    return LIST_TMO_LIVE_MS;
}
#define fetch(u, m, max) fetch_t(u, m, max, 12L)
#define fetch_list(u, m) fetch_x(u, m, 2 * 1024 * 1024, clip_mode ? 12000L : list_tmo_live(), 2)
#define fetch_seg(u, m) fetch_x(u, m, 24 * 1024 * 1024, clip_mode ? 25000L : 0L, 1)
#define fetch_init(u, m) fetch_x(u, m, 1024 * 1024, 12000L, 1)
#define LST_DONE(m) do { if (clip_mode && !clip_src[0]) free((m).d); (m).d = NULL; } while (0)

/* POST (solo para renovar el acceso de Twitch por GQL); deja el handle en GET al salir */
__attribute__((unused)) static int fetch_post(const char *url, const char *body, struct curl_slist *hl, mem_t *m, size_t max) {
    curl_easy_setopt(nc, CURLOPT_HTTPHEADER, hl);
    curl_easy_setopt(nc, CURLOPT_POSTFIELDS, body);
    int ok = fetch(url, m, max);
    curl_easy_setopt(nc, CURLOPT_HTTPHEADER, NULL);
    curl_easy_setopt(nc, CURLOPT_HTTPGET, 1L);
    return ok;
}

static void resolve(const char *base, const char *rel, char *out, int sz) {
    if (!strncmp(rel, "http://", 7) || !strncmp(rel, "https://", 8)) { snprintf(out, sz, "%s", rel); return; }
    if (rel[0] == '/' && rel[1] == '/') { const char *c = strstr(base, "//"); snprintf(out, sz, "%.*s%s", c ? (int)(c - base) : 0, base, rel); return; }
    if (rel[0] == '/') {
        const char *h = strstr(base, "//");
        const char *p = h ? strchr(h + 2, '/') : NULL;
        snprintf(out, sz, "%.*s%s", p ? (int)(p - base) : (int)strlen(base), base, rel);
        return;
    }
    const char *q = strchr(base, '?');
    int bl = q ? (int)(q - base) : (int)strlen(base);
    while (bl > 0 && base[bl - 1] != '/') bl--;
    snprintf(out, sz, "%.*s%s", bl, base, rel);
}

static char *next_line(char **p) {
    char *s = *p, *e;
    if (!s || !*s) return NULL;
    e = s + strcspn(s, "\r\n");
    if (*e) { *e++ = 0; while (*e == '\r' || *e == '\n') e++; }
    *p = e;
    return s;
}

/* elige la variante. Sin limite: la mas chica con video. Con limite (Kick): la mas
   grande con alto <= lim_h (360p), y guarda la mas liviana (160p) como reserva.
   Nunca elige >= 480p cuando hay limite. */
#define HIGH_FPS_PENALTY 150   /* v1.3: igual que el companion (variant_rank) */
static int pick_variant(char *txt, const char *base, char *out, int sz) {
    char *p = txt, *l, *pending = NULL;
    long best = -1; int found = 0;
    long fb_best = -1; int fb_hi = 0;
    char pend[512];
    fallback_url[0] = 0; fallback_h = 0; cur_h = 0;
    while ((l = next_line(&p))) {
        if (!strncmp(l, "#EXT-X-STREAM-INF", 17)) { snprintf(pend, sizeof(pend), "%s", l); pending = pend; continue; }
        if (pending && l[0] && l[0] != '#') {
            int w = 0, h = 0; long bw = 0; char *r;
            if ((r = strstr(pending, "RESOLUTION="))) sscanf(r + 11, "%dx%d", &w, &h);
            if ((r = strstr(pending, "BANDWIDTH="))) bw = atol(r + 10);
            double fps = 0;
            if ((r = strstr(pending, "FRAME-RATE="))) fps = atof(r + 11);
            int hi_fps = fps > 31.0;       /* 50/60 fps: el doble de trabajo para el decodificador */
            int audio_only = (strstr(pending, "CODECS=") && !strstr(pending, "avc1") && !strstr(pending, "avc3") && !w);
            long score;
            if (lim_h > 0) {
                if (!h || h > lim_h || audio_only) { pending = NULL; continue; }   /* nunca 480p+ */
                /* reserva: la mas baja; a igual alto, la de 30 fps */
                if (fb_best < 0 || h < fb_best || (h == fb_best && fb_hi && !hi_fps)) { fb_best = h; fb_hi = hi_fps; resolve(base, l, fallback_url, sizeof(fallback_url)); fallback_h = h; }
                /* la mas alta <= limite; 60 fps cuenta como 150 lineas menos (360p30 > 360p60, 270p30 > 360p60 > 160p30) */
                score = cur_vmode == VM_AUDIO ? bw : (long)(10000 - h) + (hi_fps ? HIGH_FPS_PENALTY : 0);
            }
            else if (cur_vmode == VM_AUDIO) score = bw;
            else if (audio_only) score = 0x7FFFFFF0;
            else if (w) {
                score = (long)w * h;
                if (h < 200) score += 200000;   /* 144p/180p solo si no hay otra */
            } else score = 300000 + bw / 100;
            if (best < 0 || score < best) {
                best = score; found = 1; cur_h = h;
                resolve(base, l, out, sz);
                if (w) snprintf(variant_info, sizeof(variant_info), T("%dp %ld kbps"), h, bw / 1000);
                else snprintf(variant_info, sizeof(variant_info), T("%ld kbps"), bw / 1000);
            }
            pending = NULL;
        }
    }
    if (fallback_h >= cur_h) fallback_url[0] = 0;
    if (found && lowq && fallback_url[0]) {   /* tras reintentos, directo a la mas liviana */
        snprintf(out, sz, "%s", fallback_url);
        cur_h = fallback_h; fallback_url[0] = 0;
        snprintf(variant_info, sizeof(variant_info), T("%dp (auto, liviano)"), fallback_h);
    }
    if (found) dlog("hls: variante %s%s", variant_info, lowq ? " [modo liviano]" : "");
    return found;
}

/* baja la lista maestra (y sub-maestras) y deja en url la variante elegida */
static int open_master(const char *murl, char *url, int usz) {
    mem_t m;
    int level;
    snprintf(url, usz, "%s", murl);
    for (level = 0; level < 3 && !abort_req; level++) {
        if (!fetch(url, &m, 2 * 1024 * 1024)) return 0;
        if (!strstr((char *)m.d, "#EXTM3U")) { FATAL(T("La dirección no es una lista HLS (.m3u8).")); free(m.d); return 0; }
        if (!strstr((char *)m.d, "#EXT-X-STREAM-INF")) { free(m.d); return 1; }
        char base[4096]; snprintf(base, sizeof(base), "%s", eff_url);
        char nu[4096];
        if (!pick_variant((char *)m.d, base, nu, sizeof(nu))) {
            free(m.d);
            FATAL("%s", lim_h ? T("El canal no ofrece 360p/160p (la Wii no puede con 480p o más).") : T("Lista maestra sin variantes."));
            return 0;
        }
        free(m.d);
        snprintf(url, usz, "%s", nu);
    }
    return 1;
}

/* v1.3: abre purl y solo pisa url si salio bien (antes, si fallaba, url quedaba con la URL de la
   maestra y el bucle la leia como lista de medios: las variantes parecian segmentos) */
static int open_master_keep(char *url, int usz) {
    static char nu[4096];
    if (!open_master(purl, nu, sizeof(nu))) return 0;
    snprintf(url, usz, "%s", nu);
    return 1;
}

/* Kick: el token JWT de playback_url vence (~10 min). Pide de nuevo el canal (a kick.com
   o al companion, que responde con la misma forma) y vuelve a abrir la lista maestra.
   Una sola peticion, solo si el video fallo. */
int kick_parse_channel(const char *json, kstream_t *info, char *url, int usz);
static int refresh_token(char *url, int usz) {
    mem_t m;
    char murl[4096];
    kstream_t ks;
    if (!refresh_api[0] || abort_req) return 0;
    /* como mucho 6 renovaciones cada 5 minutos (antes 20 por sesion: en sesiones largas
       se agotaban y el video quedaba parado) */
    {
        u64 now = gettime();
        if ((refresh_hist_n >= 6 && ticks_to_millisecs(now - refresh_hist[refresh_hist_n % 6]) < 300000) ||
            (refresh_hist_n && ticks_to_millisecs(now - refresh_hist[(refresh_hist_n - 1) % 6]) < 8000)) {
            dlog("hls: renovacion de token frenada (max. 1 cada 8 s y 6 cada 5 min)");
            return 0;
        }
        refresh_hist[refresh_hist_n % 6] = now; refresh_hist_n++;
    }
    n_refresh++;
    dlog("hls: renovando token/lista maestra (#%d)", n_refresh);
    snprintf(pstatus, sizeof(pstatus), T("Renovando acceso..."));
    if (!fetch(refresh_api, &m, 512 * 1024)) return 0;
    memset(&ks, 0, sizeof(ks));
    int live = kick_parse_channel((char *)m.d, &ks, murl, sizeof(murl));
    free(m.d);
#ifdef STRESSTEST
    if (live != 1 || strncmp(murl, "http", 4)) {
#else
    if (live != 1 || strncmp(murl, "https://", 8)) {
#endif
        if (live == 0) FATAL(T("La transmisión terminó (el canal ya no está en vivo)."));
        else snprintf(perr, sizeof(perr), T("Kick no devolvio el canal (reintento)."));
        dlog("hls: renovacion sin URL (live=%d)", live);
        return 0;
    }
    snprintf(purl, sizeof(purl), "%s", murl);
    return open_master_keep(url, usz);
}

/* vuelve a pedir la lista maestra (Kick: con token nuevo) y elige variante otra vez */
static int remaster(char *url, int usz, const char *why) {
    static u64 last_rm = 0; static int rm_streak = 0;
    u64 now = gettime();
    /* espera creciente si se repite seguido (no martillar a Kick mientras la falla sigue) */
    if (last_rm && ticks_to_millisecs(now - last_rm) < 15000) { if (rm_streak < 4) rm_streak++; } else rm_streak = 0;
    last_rm = now;
    if (rm_streak) {
        int k, ms = 1000 << rm_streak;          /* 2, 4, 8, 16 s */
        for (k = 0; k < ms / 50 && !abort_req; k++) usleep(50000);
        if (abort_req) return 0;
        last_rm = gettime();
    }
    dlog("hls: vuelvo a la lista maestra (%s)", why);
    if (refresh_api[0] && refresh_token(url, usz)) return 1;
    if (fatal_err || abort_req) return 0;
    return open_master_keep(url, usz);
}

static void *net_thread_body(void) {
    static char url[4096], segu[4096], cur_map[4096], mapu[4096];
    unsigned char *last_init = NULL; int last_init_n = 0;
    mem_t m;
    int fails = 0, slow = 0, cpu_d0 = 0, cpu_f0 = 0, cpu_s0 = 0, seg_streak = 0, behind = 0;
    cur_map[0] = 0;
    u64 cpu_t = 0, behind_t = 0, end_t = 0;
    long long next_seq = -1, last_end = -1;
    {
        int si;
        for (si = 0; si < NSOCK; si++) socks[si] = -1;
        for (si = 0; si < LFD; si++) { list_fd[si] = -1; seg_fd[si] = -1; }
    }
    nc = curl_easy_init();
    nc_list = curl_easy_init();
    if (!nc || !nc_list) {
        if (nc) { curl_easy_cleanup(nc); nc = NULL; }
        if (nc_list) { curl_easy_cleanup(nc_list); nc_list = NULL; }
        snprintf(perr, sizeof(perr), T("No se pudo iniciar libcurl.")); pstate = TP_ERROR; net_eof = 1; return NULL;
    }
    {
        static char eb[2][CURL_ERROR_SIZE];
        CURL *hs[2] = { nc, nc_list };
        for (int hi = 0; hi < 2; hi++) {
            CURL *h = hs[hi];
            sh_curl_common(h, eb[hi]);
            curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, mem_wr);
            curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, net_prog);
            curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 2000L);
            curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 6L);
            curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 8L);
            curl_easy_setopt(h, CURLOPT_TIMEOUT, 0L);
            curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(h, CURLOPT_DNS_CACHE_TIMEOUT, 600L);
            curl_easy_setopt(h, CURLOPT_FORBID_REUSE, 0L);
            curl_easy_setopt(h, CURLOPT_FRESH_CONNECT, 0L);
            curl_easy_setopt(h, CURLOPT_TCP_KEEPALIVE, 1L);
            curl_easy_setopt(h, CURLOPT_TCP_KEEPIDLE, 20L);
            curl_easy_setopt(h, CURLOPT_MAXAGE_CONN, 600L);
            curl_easy_setopt(h, CURLOPT_MAXCONNECTS, 5L);
            curl_easy_setopt(h, CURLOPT_BUFFERSIZE, 16L * 1024);
            curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
            curl_easy_setopt(h, CURLOPT_OPENSOCKETFUNCTION, open_sock);
            curl_easy_setopt(h, CURLOPT_OPENSOCKETDATA, hi ? (void *)1 : NULL);
            curl_easy_setopt(h, CURLOPT_CLOSESOCKETFUNCTION, close_sock);
        }
    }

    snprintf(pstatus, sizeof(pstatus), n_restart ? T("Reconectando...") : T("Conectando..."));
    if (clip_mode) {
        if (clip_src[0]) snprintf(url, sizeof(url), "%s", clip_src);
        else snprintf(url, sizeof(url), "mem:clip");
        snprintf(variant_info, sizeof(variant_info), vod_mode ? "640x360 VOD" : "640x360 VOD");
    } else if (n_restart && refresh_api[0]) {
        /* reinicio del vigilante: el token viejo puede estar vencido */
        if (!refresh_token(url, sizeof(url))) {
            if (fatal_err || abort_req || !open_master(purl, url, sizeof(url))) goto fail;
        }
    } else if (!open_master(purl, url, sizeof(url))) {
        if (abort_req || fatal_err || !(last_code == 403 || last_code == 401) || !refresh_token(url, sizeof(url))) goto fail;
    }
    {
        int w = 0, h = 0; char *x = strchr(variant_info, 'x');
        if (x) { w = atoi(variant_info); h = atoi(x + 1); }
        sd_stream = !w || (w * h <= 640 * 368);
        if (lim_h) sd_stream = 1;
    }
    snprintf(pstatus, sizeof(pstatus), n_restart ? T("Reconectando...") : T("Cargando..."));
    wr_u64(&last_seg_t, gettime());
    while (!abort_req) {
        if (force_reinit && cur_map[0]) {
            force_reinit = 0; cur_map[0] = 0;
            free(last_init); last_init = malloc(1); last_init_n = -1;   /* el proximo init se toma como distinto */
        }
        if (force_refresh && refresh_api[0]) {
            force_refresh = 0;
            if (!refresh_token(url, sizeof(url))) goto fail;
            snprintf(pstatus, sizeof(pstatus), T("Cargando..."));
        }
        if (clip_mode && !clip_src[0]) {
            size_t pn = clip_pl ? strlen(clip_pl) : 0;
            m.d = pn ? malloc(pn + 1) : NULL; m.n = pn; m.cap = pn + 1; m.max = pn + 1;
            if (!m.d) { snprintf(perr, sizeof(perr), "%s", T("Clip no disponible.")); goto fail; }
            memcpy(m.d, clip_pl, pn + 1);
            snprintf(eff_url, sizeof(eff_url), "https://kick.com/");
        } else if (!fetch_list(clip_mode && clip_src[0] ? clip_src : url, &m)) {
            /* 403/401/404: token vencido -> renovar ya; en timeouts puros (last_code==0) esperar 4 fallos antes de renovar */
            if (!abort_req && refresh_api[0] && (last_code == 403 || last_code == 401 || last_code == 404 || fails >= (clip_mode ? 2 : 4))) {
                if (refresh_token(url, sizeof(url))) { fails = 0; next_seq = -1; snprintf(pstatus, sizeof(pstatus), T("Cargando...")); continue; }
                if (fatal_err) goto fail;
                fails++;
            } else fails++;
            if (fails >= 6) {
                if (abort_req || fatal_err || !remaster(url, sizeof(url), "6 fallos de lista")) goto fail;
                fails = 0; next_seq = -1;
            }
            usleep((!clip_mode && fails <= 2) ? 150000 : 600000); continue;
        }
        static char base[4096]; snprintf(base, sizeof(base), "%s", eff_url);
        char *p = (char *)m.d, *l, *map_now = NULL;
        int td = 6, endlist = 0, nseg = 0, i;
        long long seq0 = 0;
        static char *seg_uri[KSEG_MAX] KW_MEM2_BSS("tp_seguri"), *seg_map[KSEG_MAX] KW_MEM2_BSS("tp_segmap");   /* v1.8.1: MEM2 */
        double xinf = 0;
        while ((l = next_line(&p))) {
            if (!strncmp(l, "#EXTINF:", 8)) xinf = atof(l + 8);
            else if (!strncmp(l, "#EXT-X-TARGETDURATION:", 22)) td = atoi(l + 22);
            else if (!strncmp(l, "#EXT-X-MEDIA-SEQUENCE:", 22)) seq0 = atoll(l + 22);
            else if (!strncmp(l, "#EXT-X-ENDLIST", 14)) endlist = 1;
            else if (!strncmp(l, "#EXT-X-KEY:", 11) && !strstr(l, "METHOD=NONE")) {
                FATAL(T("Transmisión cifrada (DRM/AES): no compatible."));
                LST_DONE(m); goto fail;
            } else if (!strncmp(l, "#EXT-X-MAP:", 11)) {
                /* fMP4 (Twitch): segmento de inicializacion (moov). Sin BYTERANGE. */
                char *u = strstr(l, "URI=\"");
                if (!u || strstr(l, "BYTERANGE")) { FATAL(T("Formato fMP4 no compatible (EXT-X-MAP con BYTERANGE).")); LST_DONE(m); goto fail; }
                u += 5; u[strcspn(u, "\"")] = 0;
                map_now = u;
            } else if (l[0] && l[0] != '#' && nseg < KSEG_MAX) { seg_dur[nseg] = xinf > 0 ? xinf : td; xinf = 0; seg_map[nseg] = map_now; seg_uri[nseg++] = l; }
        }
        if (td < 1) td = 1;
        if (td > 20) td = 20;
        fails = 0;
        if (!nseg) { LST_DONE(m); usleep(500 * 1000); continue; }
        /* lista congelada (el CDN sigue dando la misma lista) -> volver a la maestra */
        {
            u64 now = gettime();
            u32 lim = td * 3000 < 15000 ? 15000 : td * 3000;
            if (seq0 + nseg > last_end) { last_end = seq0 + nseg; end_t = now; }
            else if (!endlist && end_t && ticks_to_millisecs(now - end_t) > lim) {
                LST_DONE(m);
                dlog("hls: la lista no avanza hace %u ms (seq %lld)", (unsigned)ticks_to_millisecs(now - end_t), last_end);
                if (!remaster(url, sizeof(url), "lista congelada")) { if (fatal_err || abort_req) goto fail; for (int q = 0; q < 20 && !abort_req; q++) usleep(50000); }
                next_seq = -1; last_end = -1; end_t = gettime();
                continue;
            }
        }
        if (!clip_mode && next_seq >= 0 && next_seq < seq0 && pause_seen) {
            dlog("hls: tras la pausa el vivo siguio %lld segmentos: salto al vivo", seq0 - next_seq);
            pause_seen = 0; live_delay = 0;
        } else if (next_seq >= 0 && next_seq < seq0) {
            u64 now = gettime();
            dlog("hls: atrasado %lld segmentos, salto al vivo", seq0 - next_seq);
            if (behind_t && ticks_to_millisecs(now - behind_t) < 60000) behind++; else behind = 1;
            behind_t = now;
            if (behind >= 2 && fallback_url[0]) slow = 3;   /* la red no da: bajar a 160p */
        }
        if (!paused && next_seq >= seq0) pause_seen = 0;
        if (clip_mode && endlist) { double t = 0; int k; for (k = 0; k < nseg; k++) t += seg_dur[k]; vod_total = t; }
        if (clip_mode && next_seq < 0) {
            next_seq = seq0;   /* clip: desde el principio */
            if (seek_target >= 0) {   /* buscar: empezar en el segmento que contiene el punto */
                double t = 0, want = seek_target; int k = 0;
                while (k < nseg - 1 && t + seg_dur[k] <= want) t += seg_dur[k++];
                next_seq = seq0 + k; seek_base = t; skip_rel = want - t; seek_target = -1;
                dlog("vod: buscar %.1f s -> segmento %d (%.1f s), descartar %.1f s", want, k, t, skip_rel);
            }
        }
        if (next_seq < 0 || next_seq < seq0 || next_seq > seq0 + nseg + 2) {
            /* v1.8.1: con segmentos cortos (Kick: 2 s) arrancar 5 detras del borde (~10 s de colchon; con 3 eran ~6 s,
               o sea 3-4 s reales, poco para la Wi-Fi de la Wii) */
            /* v1.8.4: con segmentos cortos (Kick: 2 s) arrancar 8 detras del borde (~16 s; v1.8.1: 5 = ~10 s).
               Lo que ya esta publicado se baja enseguida, asi el colchon se llena antes de empezar a sonar. */
            int back = lb_live_back(td, nseg);
            next_seq = seq0 + nseg - back;
            if (next_seq < seq0) next_seq = seq0;
        }
        int got = 0, need_master = 0;
        for (i = (int)(next_seq - seq0); i < nseg && !abort_req; i++) {
            if (slow >= 3 && fallback_url[0]) break;
            /* v1.8.4: en vivo se guardan mas segmentos comprimidos por delante (hasta 12 de 2 s = ~24 s, tope 8 MB igual
               que antes): si la Wi-Fi se frena un rato, el demux sigue teniendo segmentos para llenar el audio.
               Antes eran 3 fijos (~6 s). */
            { int qlim = lb_seg_queue_limit(!clip_mode, td);
              while (!abort_req && sq_count >= qlim) usleep(20000); }
            /* v1.8.4: el tope de 8 MB se controla ya con el tamano en la mano, justo antes de encolar (sq_wait_room). */
            if (abort_req) break;
            if (seg_map[i]) {
                resolve(base, seg_map[i], mapu, sizeof(mapu));
                if (strcmp(mapu, cur_map)) {
                    mem_t im;
                    if (!fetch_init(mapu, &im) && (abort_req || !fetch_init(mapu, &im))) { LST_DONE(m); goto fail; }
                    snprintf(cur_map, sizeof(cur_map), "%s", mapu);
                    if (last_init && last_init_n == (int)im.n && !memcmp(last_init, im.d, im.n)) {
                        sp_free(im.d);                       /* mismo init con otra URL (token renovado): seguir igual */
                    } else {
                        sq_wait_room((int)im.n);
                        if (abort_req) { sp_free(im.d); break; }
                        if (last_init) sq_push(NULL, 0);     /* init distinto (anuncio o cambio de calidad): reabrir demuxer */
                        free(last_init);
                        last_init = malloc(im.n); last_init_n = (int)im.n;
                        if (last_init) memcpy(last_init, im.d, im.n);
                        sq_push(im.d, (int)im.n);
                    }
                }
            }
            resolve(base, seg_uri[i], segu, sizeof(segu));
            mem_t s;
            u64 ts0 = gettime();
            int sok = fetch_seg(segu, &s);
            /* v1.8.7: hasta 2 reintentos rapidos (3 intentos en total) con 250 ms de respiro */
            for (int rt = 0; !sok && rt < 2 && !abort_req && last_code != 403 && last_code != 401 && last_code != 404; rt++) {
                for (int q = 0; q < 5 && !abort_req; q++) usleep(50000);
                sok = !abort_req && fetch_seg(segu, &s);
            }
            if (sok) {
                /* red lenta: si 3 segmentos seguidos tardan mas del 85% de su duracion, bajar a 160p */
                u32 ms = ticks_to_millisecs(gettime() - ts0);
                last_seg_ms = ms;
                if (fallback_url[0] && ms > (u32)(td * 850)) slow++; else slow = 0;
                if (!seg_map[i] && s.n >= 188 && s.d[0] != 0x47) {
                    /* buscar el primer byte de sincronia TS */
                    size_t o = 0;
                    while (o + 188 < s.n && !(s.d[o] == 0x47 && s.d[o + 188] == 0x47)) o++;
                    if (o + 188 >= s.n) { sp_free(s.d); snprintf(perr, sizeof(perr), T("El segmento no es MPEG-TS.")); LST_DONE(m); goto fail; }
                    memmove(s.d, s.d + o, s.n - o); s.n -= o;
                }
                sq_wait_room((int)s.n);
                if (abort_req) { sp_free(s.d); break; }
                sq_push(s.d, (int)s.n);
                got++; n_seg_ok++; seg_streak = 0;
                wr_u64(&last_seg_t, gettime()); wr_u64((volatile u64 *)&cur_seq, (u64)(seq0 + i));
            } else if (!abort_req) {
                n_seg_fail++;
                if (clip_mode && (last_code == 403 || last_code == 401 || last_code == 404)) { FATAL(T("Kick denego el acceso al clip (%ld)."), last_code); LST_DONE(m); goto fail; }
                if (++seg_streak >= 3) { need_master = 1; next_seq = seq0 + i + 1; break; }
            }
            next_seq = seq0 + i + 1;
            /* CPU: si en 8 s se descarta mas del 40% de los cuadros (la Wii no llega
               a decodificar 360p a tiempo) o se muestran menos de 4 cuadros/s, se baja a 160p */
            if (fallback_url[0] && has_video && pstate == TP_PLAYING) {
                u64 now = gettime();
                u64 lpc = rd_u64(&last_pic_call);
                if (ticks_to_millisecs(now - lpc) > 300 || paused || (rd_u64(&unpause_t) && ticks_to_millisecs(now - rd_u64(&unpause_t)) < 4000)) cpu_t = 0;   /* menu abierto o pausa: no medir */
                else if (!cpu_t) { cpu_t = now; cpu_d0 = ndropped; cpu_f0 = nframes; cpu_s0 = nshown; }
                else if (ticks_to_millisecs(now - cpu_t) >= 8000) {   /* ventana 8 s (antes 12) */
                    int dd = ndropped - cpu_d0, ff = nframes - cpu_f0, ss = nshown - cpu_s0;
                    if (dd > 70 && dd * 100 > ff * 40) slow = 3;
                    if (ss < 32 && dd > 20) slow = 3;
                    if (slow >= 3) dlog("cpu: 8 s con %d decodificados, %d descartados, %d mostrados -> 160p", ff, dd, ss);
                    cpu_t = now; cpu_d0 = ndropped; cpu_f0 = nframes; cpu_s0 = nshown;
                }
            }
            if (slow >= 3 && fallback_url[0]) break;
            /* la URL del segmento cambio la URL efectiva: recuperar la de la lista */
        }
        LST_DONE(m);
        if (slow >= 3 && fallback_url[0]) {
            dlog("hls: red/CPU lenta (ultimo segmento %u ms, td %d s) -> %dp", (unsigned)last_seg_ms, td, fallback_h);
            snprintf(url, sizeof(url), "%s", fallback_url);
            snprintf(variant_info, sizeof(variant_info), T("%dp (auto, liviano)"), fallback_h);
            cur_h = fallback_h; fallback_url[0] = 0; slow = 0; n_downgrade++;
            last_end = -1; end_t = 0;
            if (lim_h && !lowq) lowq = 1;   /* v1.3: al renovar la lista no volver a 360p (otro tiron de 8 s) */
            continue;
        }
        if (need_master) {
            dlog("hls: 3 segmentos seguidos fallaron (http %ld)", last_code);
            seg_streak = 0;
            if (!remaster(url, sizeof(url), "segmentos fallan")) { if (fatal_err || abort_req) goto fail; for (int q = 0; q < 20 && !abort_req; q++) usleep(50000); }
            next_seq = -1; last_end = -1; end_t = 0;
            continue;
        }
        if (endlist && next_seq >= seq0 + nseg) { net_eof = 1; dlog("hls: fin de la lista (ENDLIST)"); break; }
        if (!got) {
            int k, wait = td * 500;
            if (!clip_mode) { wait = (starved || full_blocks() < 36) ? 250 : 500; }
            else if (wait < 1000) wait = 1000;
            for (k = 0; k < wait / 50 && !abort_req; k++) usleep(50000);
        }
    }
    net_eof = 1;
    free(last_init);
    free(lst_buf); lst_buf = NULL; lst_cap = 0;
    curl_easy_cleanup(nc); nc = NULL;
    curl_easy_cleanup(nc_list); nc_list = NULL;
    return NULL;
fail:
    if (!abort_req) { pstate = TP_ERROR; if (!perr[0]) snprintf(perr, sizeof(perr), "%s", T("No se pudo abrir la transmisión.")); dlog("hls: error: %s%s", perr, fatal_err ? " (definitivo)" : ""); }
    net_eof = 1;
    free(last_init);
    free(lst_buf); lst_buf = NULL; lst_cap = 0;
    curl_easy_cleanup(nc); nc = NULL;
    curl_easy_cleanup(nc_list); nc_list = NULL;
    return NULL;
}
static void *net_thread(void *arg) { (void)arg; net_thread_body(); net_done = 1; return NULL; }

/* ================================================================== demux + audio */
static int io_read(void *o, uint8_t *b, int sz) {
    (void)o;
    /* despues de la marca de init nuevo, EOF "pegajoso": el demuxer viejo no debe
       comerse el init ni los fragmentos que siguen (son para el demuxer nuevo) */
    if (reopen_req) return AVERROR_EOF;
    while (!abort_req) {
        if (rd_seg && rd_pos < rd_seg->n) {
            int k = rd_seg->n - rd_pos;
            if (k > sz) k = sz;
            memcpy(b, rd_seg->d + rd_pos, k);
            rd_pos += k;
            return k;
        }
        if (rd_seg) { sp_free(rd_seg->d); free(rd_seg); rd_seg = NULL; }
        rd_seg = sq_pop(); rd_pos = 0;
        if (rd_seg && rd_seg->n == 0) { free(rd_seg); rd_seg = NULL; reopen_req = 1; return AVERROR_EOF; }
        if (rd_seg) continue;
        if (net_eof) return AVERROR_EOF;
        audio_check_start_resume();
        usleep(5000);
    }
    return AVERROR_EXIT;
}
static int io_interrupt(void *o) { (void)o; return abort_req; }

static void vq_push(AVPacket *pk) {
    int key = (pk->flags & AV_PKT_FLAG_KEY) != 0;
    if (vq_needkey && !key) { ndropped++; return; }
    if (vq_count() >= VQ_MAX - 1 || vq_bytes > 5 * 1024 * 1024) { vq_needkey = 1; ndropped++; return; }
    vq_needkey = 0;
    AVPacket *c = av_packet_clone(pk);
    if (!c) return;
    c->pos = vgen;                       /* generacion de vpar con la que hay que decodificarlo */
    vq[vq_w] = c;
    LWP_MutexLock(mtx); vq_bytes += c->size; LWP_MutexUnlock(mtx);
    vq_w = (vq_w + 1) % VQ_MAX;
}

/* espera el primer segmento y mira si es MPEG-TS (0x47) o fMP4 (ftyp/moov/styp) */
static const char *detect_format(void) {
    while (!abort_req) {
        seg_t *h;
        LWP_MutexLock(mtx);
        h = (rd_seg && rd_pos < rd_seg->n) ? rd_seg : sq_head;
        int n = h ? h->n : -1;
        unsigned char b[8] = { 0 };
        if (h && n >= 8) memcpy(b, h->d + (h == rd_seg ? rd_pos : 0), 8);
        LWP_MutexUnlock(mtx);
        if (n >= 8) {
            if (!memcmp(b + 4, "ftyp", 4) || !memcmp(b + 4, "moov", 4) || !memcmp(b + 4, "styp", 4)) return "mov";
            return "mpegts";
        }
        if (n == 0) { seg_t *x = sq_pop(); if (x) { sp_free(x->d); free(x); } continue; }   /* marca suelta */
        if (net_eof) return NULL;
        usleep(5000);
    }
    return NULL;
}

static void *dmx_thread_body(void *arg) {
    AVFormatContext *fc = NULL;
    AVIOContext *io = NULL;
    AVCodecContext *ac = NULL;
    aconv_t conv = { 0 };   /* v1.8.4: conversor que se rearma si cambian canales/frecuencia (de TwitchWii 5f7e1d9) */
    AVPacket *pk = NULL; AVFrame *fr = NULL;
    int ai = -1, vi = -1, opened = 0;
    static short outbuf[8192 * 2];
    double a_next = -1;
    /* v1.8.7: linea de tiempo continua en vivo (evita que un salto de PTS por segmento saltado congele el video) */
    double off[2] = { 0, 0 }, rawlast[2] = { -1e18, -1e18 }, v_last_n = -1;
    int rawok[2] = { 0, 0 };
    /* v1.8.7 r6: cola de saltos que hizo cada pista y que la otra todavia no alcanzo. Si una pista salta dos veces
       antes de que la otra llegue al primer salto, la otra tiene que tomar el off del salto en cuya linea cayo. */
    struct { double start, end, off, age; } pq[2][4];
    int pn[2] = { 0, 0 };
    /* union chica provisoria: se deshace si en el segundo siguiente esta pista vuelve a su linea anterior */
    int sj_wait[2] = { 0, 0 };
    double sj_old[2] = { 0, 0 }, sj_age[2] = { 0, 0 }, sj_key[2] = { 0, 0 };
    double base_raw[2] = { 0, 0 };   /* ultimo PTS con paso normal, antes de un hueco o salto */
    int base_steps[2] = { 0, 0 };
    int base_hold[2] = { 0, 0 };  /* hubo un paso irregular reciente: conservar la linea anterior */
    double base_age[2] = { 0, 0 }; /* tiempo que lleva retenida la base */
#define TL_JUMP 1.5
    u64 t_start = gettime();
    (void)arg;

    pk = av_packet_alloc(); fr = av_frame_alloc();
    while (!abort_req) {
        /* (re)abrir el demuxer: al empezar y cada vez que llega un init fMP4 nuevo */
        const char *fmt = detect_format();
        if (!fmt) break;
        reopen_req = 0;
        unsigned char *ib = av_malloc(32768);
        io = avio_alloc_context(ib, 32768, 0, NULL, io_read, NULL, NULL);
        fc = avformat_alloc_context();
        if (!io || !fc || !pk || !fr) { snprintf(perr, sizeof(perr), T("Sin memoria.")); pstate = TP_ERROR; goto out; }
        fc->pb = io;
        fc->interrupt_callback.callback = io_interrupt;
        fc->probesize = 512 * 1024;
        fc->max_analyze_duration = 2 * AV_TIME_BASE;
        if (avformat_open_input(&fc, "", av_find_input_format(fmt), NULL) < 0) {
            if (!abort_req && pstate != TP_ERROR) { snprintf(perr, sizeof(perr), T("No se pudo leer el video (%s)."), fmt[0] == 'm' && fmt[1] == 'o' ? "fMP4" : "MPEG-TS"); pstate = TP_ERROR; }
            goto out;
        }
        ai = -1; vi = -1;
        if (opened) {   /* reapertura: el audio puede cambiar de parametros */
            avcodec_free_context(&ac); aconv_free(&conv);
        }
        opened++;
        if (pstate != TP_ERROR && pstate != TP_PLAYING) { snprintf(pstatus, sizeof(pstatus), T("Llenando buffer...")); pstate = TP_BUFFERING; }
        while (!abort_req) {
            while (paused && !abort_req && pstate == TP_PLAYING) usleep(10000);   /* pausa: no leer mas */
            int r = av_read_frame(fc, pk);
            if (r < 0) break;
            if (clip_mode && pk->stream_index < (int)fc->nb_streams && (pk->pts != AV_NOPTS_VALUE || pk->dts != AV_NOPTS_VALUE)) {
                AVStream *s0 = fc->streams[pk->stream_index];
                double pp = (pk->pts != AV_NOPTS_VALUE ? pk->pts : pk->dts) * av_q2d(s0->time_base);
                if (!pts_first_ok) { pts_first = pp; pts_first_ok = 1; }
                if (skip_rel > 0.05 && pp < pts_first + skip_rel) { vq_needkey = 1; av_packet_unref(pk); continue; }   /* buscar: descartar hasta el punto */
            }
            AVStream *st = (pk->stream_index < (int)fc->nb_streams) ? fc->streams[pk->stream_index] : NULL;
            if (!st) { av_packet_unref(pk); continue; }
            int ct = st->codecpar->codec_type;
            if (ai < 0 && ct == AVMEDIA_TYPE_AUDIO && (st->codecpar->codec_id == AV_CODEC_ID_AAC || st->codecpar->codec_id == AV_CODEC_ID_MP3 || st->codecpar->codec_id == AV_CODEC_ID_AAC_LATM)) {
                const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
                ac = c ? avcodec_alloc_context3(c) : NULL;
                if (ac && avcodec_parameters_to_context(ac, st->codecpar) >= 0 && avcodec_open2(ac, c, NULL) >= 0) { ai = pk->stream_index; has_audio = 1; }
                else avcodec_free_context(&ac);
            }
            if (vi < 0 && ct == AVMEDIA_TYPE_VIDEO && st->codecpar->codec_id == AV_CODEC_ID_H264 && cur_vmode != VM_AUDIO) {
                AVCodecParameters *np = avcodec_parameters_alloc();
                avcodec_parameters_copy(np, st->codecpar);
                LWP_MutexLock(mtx);
                AVCodecParameters *old = vpar;
                vpar = np; vtb = st->time_base; vgen++;
                LWP_MutexUnlock(mtx);
                if (old) avcodec_parameters_free(&old);
                vi = pk->stream_index; has_video = 1;
            }
            if (!clip_mode && (pk->stream_index == ai || pk->stream_index == vi) && (pk->pts != AV_NOPTS_VALUE || pk->dts != AV_NOPTS_VALUE)) {
                int tr = (pk->stream_index == vi) ? 1 : 0, oth = !tr;
                double tb = av_q2d(st->time_base);
                double raw = (pk->dts != AV_NOPTS_VALUE ? pk->dts : pk->pts) * tb;
                int base_rebase = 0;
                if (!rawok[tr]) { off[tr] = rawok[oth] ? off[oth] : 0.0; pn[oth] = 0; sj_wait[tr] = 0; }
                else {
                    if (sj_wait[tr]) {
                        /* confirmar o deshacer la union chica: volver a la linea anterior = seguir desde antes de la union */
                        double cst = (pk->duration > 0) ? pk->duration * tb : 0.04;
                        if (cst <= 0 || cst > 0.5) cst = 0.04;
                        double back_err = fabs(raw - (base_raw[tr] + (base_steps[tr] + 1) * cst));
                        sj_age[tr] += fabs(raw - rawlast[tr]);
                        if (back_err <= 0.45) {
                            off[tr] = sj_old[tr]; sj_wait[tr] = 0;
                            base_rebase = 1;
                        } else if (sj_age[tr] > 1.0 || fabs(raw - rawlast[tr]) > TL_JUMP) {
                            int q;
                            for (q = 0; q < pn[oth] && pq[oth][q].start != sj_key[tr]; q++) ;
                            if (q < pn[oth]) {
                                memmove(&pq[oth][0], &pq[oth][q + 1], sizeof(pq[oth][0]) * (pn[oth] - q - 1));
                                pn[oth] -= q + 1;
                            }
                            sj_wait[tr] = 0;
                            base_rebase = 1;
                        }
                    }
                    if (fabs(raw - rawlast[tr]) > TL_JUMP) {
                        /* v1.8.7 r6: copiar el off de un salto pendiente de la otra pista solo si este PTS cayo en la
                           linea de ese salto (dentro de su rango de PTS, con 3 s de margen). */
                        double step = (pk->duration > 0) ? pk->duration * tb : 0.04;
                        if (step <= 0 || step > 0.5) step = 0.04;
                        double anchor;
                        if (tr) anchor = v_last_n >= 0 ? v_last_n + step : rawlast[1] + off[1] + step;
                        else anchor = a_next >= 0 ? a_next : rawlast[0] + off[0] + step;
                        int q, best = -1; double bd = 3.0;
                        if (rawok[oth]) for (q = 0; q < pn[oth]; q++) {
                            double lo = pq[oth][q].start, hi = pq[oth][q].end, d;
                            if (lo > hi) { double t = lo; lo = hi; hi = t; }
                            d = raw < lo ? lo - raw : raw > hi ? raw - hi : 0.0;
                            if (d <= bd) { bd = d; best = q; }
                        }
                        if (best >= 0) {
                            off[tr] = pq[oth][best].off;
                            memmove(&pq[oth][0], &pq[oth][best + 1], sizeof(pq[oth][0]) * (pn[oth] - best - 1));
                            pn[oth] -= best + 1;
                            sj_wait[tr] = 0;
                        }
                        else {
                            /* primera en saltar: seguir donde terminaba esta misma pista */
                            off[tr] = anchor - raw;
                            if (pn[tr] == 4) { memmove(&pq[tr][0], &pq[tr][1], sizeof(pq[tr][0]) * 3); pn[tr] = 3; }
                            pq[tr][pn[tr]].start = pq[tr][pn[tr]].end = raw;
                            pq[tr][pn[tr]].off = off[tr]; pq[tr][pn[tr]].age = 0.0; pn[tr]++;
                            dlog("demux: salto PTS pista %d (%.2f -> %.2f s), off=%.2f", tr, rawlast[tr], raw, off[tr]);

                        }
                        /* salto real resuelto: la linea nueva es la base */
                        base_rebase = 1;
                    } else if (pn[oth] || sj_wait[tr]) {
                        /* salto chico (<= TL_JUMP): unirse solo si este PTS cayo en la linea de un salto pendiente y usarla
                           deja la salida claramente mas continua que conservar el off actual. */
                        int q, best = -1; double bd = 3.0;
                        if (!sj_wait[tr] && rawok[oth]) for (q = 0; q < pn[oth]; q++) {
                            double lo = pq[oth][q].start, hi = pq[oth][q].end, d;
                            if (lo > hi) { double t = lo; lo = hi; hi = t; }
                            d = raw < lo ? lo - raw : raw > hi ? raw - hi : 0.0;
                            if (d <= bd) { bd = d; best = q; }
                        }
                        int join = 0;
                        if (best >= 0) {
                            double st_step = (pk->duration > 0) ? pk->duration * tb : 0.04;
                            if (st_step <= 0 || st_step > 0.5) st_step = 0.04;
                            double keep_err = fabs((raw - rawlast[tr]) - st_step);
                            double join_err = fabs((raw + pq[oth][best].off) - (rawlast[tr] + off[tr]) - st_step);
                            join = join_err <= 0.35 && keep_err >= join_err + 0.5;
                        }
                        if (join) {
                            /* provisoria: se confirma si esta pista sigue en la linea nueva durante 1 s */
                            sj_old[tr] = off[tr]; sj_age[tr] = 0.0;
                            /* guardar la linea anterior a la irregularidad que llevo a esta union */
                            if (base_rebase || !base_hold[tr]) {
                                base_raw[tr] = rawlast[tr]; base_steps[tr] = 0;
                            }
                            base_hold[tr] = 1; base_age[tr] = 0.0; base_rebase = 0;
                            sj_key[tr] = pq[oth][best].start; sj_wait[tr] = 1;
                            off[tr] = pq[oth][best].off;
                        } else {
                            /* esta pista sigue en la linea vieja: cada salto pendiente vence a los 3 s */
                            double adv = fabs(raw - rawlast[tr]);
                            int w = 0;
                            for (q = 0; q < pn[oth]; q++) {
                                pq[oth][q].age += adv;
                                if (pq[oth][q].age <= 3.0) pq[oth][w++] = pq[oth][q];
                            }
                            pn[oth] = w;
                        }
                    }
                }
                {
                    double bst = (pk->duration > 0) ? pk->duration * tb : 0.04;
                    if (bst <= 0 || bst > 0.5) bst = 0.04;
                    int irregular = rawok[tr] && (fabs((raw - rawlast[tr]) - bst) > 0.5 || fabs(raw - rawlast[tr]) > TL_JUMP);
                    if (!rawok[tr]) {
                        base_raw[tr] = raw; base_steps[tr] = 0; base_hold[tr] = 0; base_age[tr] = 0.0;
                    } else if (sj_wait[tr]) {
                        /* la union provisoria conserva su base hasta que se confirme o se deshaga */
                        base_steps[tr]++;
                    } else if (base_rebase) {
                        base_raw[tr] = raw; base_steps[tr] = 0; base_hold[tr] = 0; base_age[tr] = 0.0;
                    } else if (irregular) {
                        if (!base_hold[tr]) {
                            base_raw[tr] = rawlast[tr]; base_steps[tr] = 1;
                            base_hold[tr] = 1; base_age[tr] = 0.0;
                        } else base_steps[tr]++;
                    } else if (base_hold[tr]) {
                        base_steps[tr]++;
                        base_age[tr] += bst;
                        /* tras un tramo corto de pasos normales, esta pista ya se estabilizo */
                        if (base_age[tr] >= 1.0) {
                            base_raw[tr] = raw; base_steps[tr] = 0; base_hold[tr] = 0; base_age[tr] = 0.0;
                        }
                    } else {
                        base_raw[tr] = raw; base_steps[tr] = 0;
                    }
                }
                rawlast[tr] = raw; rawok[tr] = 1;
                if (pn[tr]) pq[tr][pn[tr] - 1].end = raw;
                if (tr) v_last_n = raw + off[1];
                if (off[tr] != 0.0 && tb > 0) {
                    int64_t delta = (int64_t)llround(off[tr] / tb);
                    if (pk->pts != AV_NOPTS_VALUE) pk->pts += delta;
                    if (pk->dts != AV_NOPTS_VALUE) pk->dts += delta;
                }
            }
            if (pk->stream_index == ai) {
                if (avcodec_send_packet(ac, pk) >= 0) {
                    while (avcodec_receive_frame(ac, fr) == 0) {
                        double pts = fr->best_effort_timestamp != AV_NOPTS_VALUE ? fr->best_effort_timestamp * av_q2d(st->time_base) : a_next;
                        /* v1.8.4: el audio puede pasar de estereo a mono (o de frecuencia) en un empalme; antes el conversor
                           quedaba armado para el primer formato y swr_convert leia un plano que no existia (cuelgue).
                           aconv_begin revisa cada cuadro y rearma el conversor si cambio; los cuadros invalidos se saltan. */
                        int n = aconv_begin(&conv, fr);
                        if (n < 0) { if (a_next < 0) snprintf(perr, sizeof(perr), T("No se pudo convertir el audio.")); continue; }
                        if (conv.rebuilt) dlog("audio: conversor para %d Hz, %d canal(es), formato %d", fr->sample_rate, fr->ch_layout.nb_channels, fr->format);
                        while (!abort_req && (n = aconv_next(&conv, fr, outbuf, 8192)) > 0) {
                            push_pcm(outbuf, n, pts);
                            pts += n / 48000.0; a_next = pts;
                        }
                    }
                }
            } else if (pk->stream_index == vi) {
                vq_push(pk);
            } else if (ai < 0 && vi >= 0 && ticks_to_millisecs(gettime() - t_start) > 4000 && pstate == TP_BUFFERING) {
                go_playing();   /* sin audio */
            }
            if (!has_audio && has_video && pstate == TP_BUFFERING && ticks_to_millisecs(gettime() - t_start) > 4000) go_playing();
            av_packet_unref(pk);
        }
        avformat_close_input(&fc);
        if (io) { av_freep(&io->buffer); avio_context_free(&io); }
        if (!reopen_req || abort_req) break;
    }
    if (clip_mode && net_eof && !abort_req && pstate != TP_ERROR) {
        dlog("demux: fin del clip");
    } else if (!abort_req && pstate != TP_ERROR) {
        if (!perr[0]) snprintf(perr, sizeof(perr), T("La transmisión terminó o se cortó."));
        dlog("demux: fin: %s", perr);
        pstate = TP_ERROR;
    }
out:
    av_frame_free(&fr); av_packet_free(&pk);
    avcodec_free_context(&ac);
    aconv_free(&conv);
    if (fc) avformat_close_input(&fc);
    if (io) { av_freep(&io->buffer); avio_context_free(&io); }
    return NULL;
}
static void *dmx_thread(void *arg) { dmx_thread_body(arg); dmx_done = 1; return NULL; }

/* ================================================================== video */
static void store_frame(AVFrame *f, double pts) {
    int k = -1, i, j;
    u64 w0 = gettime();
    while (!abort_req) {
        for (i = 0; i < NPIC; i++) if (pic_state[i] == P_FREE) { k = i; break; }
        if (k >= 0) break;
        /* si nadie consume cuadros en 400 ms (reloj de audio parado o menu abierto),
           descartar el mas viejo en vez de bloquear el decodificador para siempre */
        if (ticks_to_millisecs(gettime() - w0) > 400) {
            int old = -1;
            LWP_MutexLock(mtx);
            for (i = 0; i < NPIC; i++) if (pic_state[i] == P_READY && (old < 0 || pics[i].pts < pics[old].pts)) old = i;
            if (old >= 0) { pic_state[old] = P_WRITING; k = old; }
            LWP_MutexUnlock(mtx);
            if (k >= 0) { ndropped++; break; }
            w0 = gettime();
        }
        usleep(3000);
    }
    if (k < 0) return;
    pic_state[k] = P_WRITING;
    tv_pic_t *p = &pics[k];
    int fw = f->width, fh = f->height, step = 1;
    while (fw / step > PIC_MAXW || fh / step > PIC_MAXH) step++;
    int dw = (fw / step) & ~1, dh = (fh / step) & ~1;
    p->aspect = (float)fw / fh;
    if (f->sample_aspect_ratio.num > 0 && f->sample_aspect_ratio.den > 0)
        p->aspect *= (float)f->sample_aspect_ratio.num / f->sample_aspect_ratio.den;
    p->w = dw; p->h = dh; p->sw = fw; p->sh = fh; p->pts = pts;
    for (j = 0; j < dh; j++) {
        const u8 *s = f->data[0] + j * step * f->linesize[0];
        u8 *d = p->y + j * dw;
        if (step == 1) memcpy(d, s, dw);
        else for (i = 0; i < dw; i++) d[i] = s[i * step];
    }
    for (j = 0; j < dh / 2; j++) {
        const u8 *su = f->data[1] + j * step * f->linesize[1], *sv = f->data[2] + j * step * f->linesize[2];
        u8 *du = p->u + j * (dw / 2), *dv = p->v + j * (dw / 2);
        if (step == 1) { memcpy(du, su, dw / 2); memcpy(dv, sv, dw / 2); }
        else for (i = 0; i < dw / 2; i++) { du[i] = su[i * step]; dv[i] = sv[i * step]; }
    }
    pic_state[k] = P_READY;
}

static void *vid_thread_body(void *arg) {
    AVCodecContext *vc = NULL;
    AVFrame *fr = av_frame_alloc();
    u64 last_store = 0;
    long long dec_gen = -1;
    (void)arg;
    while (!abort_req) {
        if (vq_r == vq_w || paused) { usleep(4000); continue; }
        AVPacket *pk = vq[vq_r];
        vq[vq_r] = NULL;
        LWP_MutexLock(mtx); vq_bytes -= pk->size; LWP_MutexUnlock(mtx);
        vq_r = (vq_r + 1) % VQ_MAX;
        if (vc && pk->pos != dec_gen) avcodec_free_context(&vc);   /* init fMP4 nuevo: otro SPS/PPS */
        if (!vc) {
            const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_H264);
            vc = avcodec_alloc_context3(c);
            LWP_MutexLock(mtx);
            if (vpar) avcodec_parameters_to_context(vc, vpar);
            dec_gen = vgen;
            LWP_MutexUnlock(mtx);
            vc->thread_count = 1;
            vc->flags2 |= AV_CODEC_FLAG2_FAST;
            if (avcodec_open2(vc, c, NULL) < 0) { avcodec_free_context(&vc); av_packet_free(&pk); has_video = 0; dlog("video: no abre el decodificador H.264"); break; }
        }
        int valid = 0;
        double clock = tp_clock(&valid);
        double ppts = pk->pts != AV_NOPTS_VALUE ? pk->pts * av_q2d(vtb) : (pk->dts != AV_NOPTS_VALUE ? pk->dts * av_q2d(vtb) : -1);
        double lag = (valid && ppts >= 0) ? clock - ppts : 0;
        int key = (pk->flags & AV_PKT_FLAG_KEY) != 0;
        if (lag > 30 || lag < -30) lag = 0;      /* discontinuidad: no descartar */
        /* v1.3: sin filtro de desbloqueo tambien en 360p/270p (antes solo > 640x368): es ~20-30% del
           tiempo de decodificacion H.264 por software; a esta resolucion apenas se nota. 160p lo conserva. */
        vc->skip_loop_filter = (vc->height >= 240 || vc->width * vc->height > 640 * 368) ? AVDISCARD_ALL : AVDISCARD_DEFAULT;
        if (lag > 1.2 && !key) { av_packet_free(&pk); ndropped++; continue; }
        vc->skip_frame = lag > 0.3 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
        u64 td0 = gettime();
        int sent = avcodec_send_packet(vc, pk) >= 0;
        tp_dec_us += ticks_to_microsecs(gettime() - td0);
        if (sent) {
            while (1) {
                td0 = gettime();
                int rr = avcodec_receive_frame(vc, fr);
                tp_dec_us += ticks_to_microsecs(gettime() - td0);
                if (rr != 0) break;
                double fpts = fr->best_effort_timestamp != AV_NOPTS_VALUE ? fr->best_effort_timestamp * av_q2d(vtb) : ppts;
                nframes++;
                stream_w = fr->width; stream_h = fr->height;
                clock = tp_clock(&valid);
                if (valid && fpts < clock - 0.25 && fpts > clock - 30 && ticks_to_millisecs(gettime() - last_store) < 700) { ndropped++; continue; }
                if (fr->format != AV_PIX_FMT_YUV420P && fr->format != AV_PIX_FMT_YUVJ420P) continue;
                store_frame(fr, fpts);
                last_store = gettime();
            }
        }
        av_packet_free(&pk);
        if (prio_boost || starved) usleep(2000);
    }
    avcodec_free_context(&vc);
    av_frame_free(&fr);
    return NULL;
}
static void *vid_thread(void *arg) { vid_thread_body(arg); vid_done = 1; return NULL; }

/* ================================================================== hilo principal */
static void wd_tick(void);

/* v1.8.4: prioridades adaptativas. En la Wii real el H.264 de 360p ocupa casi toda la CPU; con la red (50) y el
 * demux/audio (54) por debajo del video (56) la descarga y el audio solo corren cuando el video espera, y si el colchon
 * baja se corta el sonido. Subirlos siempre por encima del video ya se probo en v1.8.1 y el H.264 no arrancaba.
 * Ahora: prioridades normales mientras el colchon esta sano; si baja de ~4 s (o se corto el audio) red 58 / demux 57
 * pasan por encima del video hasta que vuelve a ~7 s. Asi el arranque sigue igual y los baches se recuperan antes. */
#define PRIO_NET_BOOST 58
#define PRIO_DMX_BOOST 57
/* v1.8.7: revertido el cambio de prioridades de v1.8.4 (subir red 58 / demux 57 encima de video 56 dejaba al H.264
 * en 0 fps -> reinicios "video congelado", incluso en 160p). Ahora red=50 / demux=54 / video=56 quedan fijas y,
 * cuando prio_boost==1 (colchon < 4 s), vid_thread cede 2 ms tras cada cuadro para que red y demux corran sin ahogar el video. */
static void prio_apply(void) {
    if (guard_low) return;
    if (th_net != LWP_THREAD_NULL && !net_done) LWP_SetThreadPriority(th_net, PRIO_NET);
    if (th_dmx != LWP_THREAD_NULL && !dmx_done) LWP_SetThreadPriority(th_dmx, PRIO_DMX);
}
static void prio_adapt(void) {
    int playing = pstate == TP_PLAYING && voice_on && !paused && has_audio && !clip_mode;
    int d = lb_boost_decision(prio_boost, playing, full_blocks(), starved, net_done || dmx_done);
    if (d < 0) return;
    prio_boost = d;
    dlog("player: cesion de video %s (audio %d/%d blq%s)", d ? "activa" : "normal", full_blocks(), NBLK, starved ? ", sin audio" : "");
}
/* v1.6: medicion de tirones (se registra cada 10 s en log.txt como "TIRONES"):
 *   gap   = tiempo entre dos cuadros nuevos mostrados mayor a 1,5 veces la duracion del cuadro (se nota como tiron)
 *   skip  = cuadros listos que se descartaron sin mostrar porque ya venia uno mas nuevo
 *   late  = cuadro mostrado con el reloj del audio mas de 80 ms adelantado
 *   loop  = el hilo principal tardo mas de 50 ms entre dos pedidos de cuadro
 *   starve= el DSP se quedo sin audio */
static struct { int shown, skip, gap, gapmax, late, latemax, loop, loopmax, starve0, vqmin, vqmax, tot_shown, tot_gap, tot_late, tot_loop, tot_skip; u64 t0; } st = { .vqmin = 1 << 30 };
static u64 st_last_call = 0, st_last_new = 0; static double st_last_pts = -1; static volatile int st_ptr = 0, st_ptr0 = 0;
void tp_note_ptr(void) { st_ptr++; }
static void st_log(u64 now) {
    st.tot_shown += st.shown; st.tot_gap += st.gap; st.tot_late += st.late; st.tot_loop += st.loop; st.tot_skip += st.skip;
    dlog("TIRONES: 10s: mostrados %d, saltados %d, gap>1,5x %d (max %d ms), tarde>80ms %d (max %d ms), hilo>50ms %d (max %d ms), audio-sin-datos %d, decod-descartados %d, cola video %d..%d, colas seg %d, dec %u us/cuadro, puntero %d movs | TOTAL mostrados %d gap %d tarde %d hilo %d saltados %d",
         st.shown, st.skip, st.gap, st.gapmax, st.late, st.latemax, st.loop, st.loopmax, st_starve - st.starve0, ndropped, st.vqmin == (1 << 30) ? 0 : st.vqmin, st.vqmax, sq_count,
         nframes ? (unsigned)(tp_dec_us / nframes) : 0, st_ptr - st_ptr0, st.tot_shown, st.tot_gap, st.tot_late, st.tot_loop, st.tot_skip);
    st.shown = st.skip = st.gap = st.gapmax = st.late = st.latemax = st.loop = st.loopmax = 0; st_ptr0 = st_ptr; st.starve0 = st_starve; st.vqmin = 1 << 30; st.vqmax = 0; st.t0 = now;
}
const tv_pic_t *tp_picture(void) {
    int i, valid = 0, best = -1, minp = -1;
    double clock = tp_clock(&valid);
    u64 now0 = gettime();
    if (last_pic_call && ticks_to_millisecs(now0 - last_pic_call) > 1000) {
        /* volvemos de un menu: no contar ese tiempo como video congelado */
        wr_u64(&last_show_t, now0); wr_u64(&last_clk_move, now0);
    }
    if (pstate == TP_PLAYING && st_last_call && !paused) { int dt = (int)ticks_to_millisecs(now0 - st_last_call); if (dt > 50 && dt < 2000) { st.loop++; if (dt > st.loopmax) st.loopmax = dt; } }
    st_last_call = now0;
    wr_u64(&last_pic_call, now0);
    if (pstate == TP_IDLE) return NULL;
    wd_tick();
    LWP_MutexLock(mtx);
    for (i = 0; i < NPIC; i++) {
        if (pic_state[i] != P_READY) continue;
        if (minp < 0 || pics[i].pts < pics[minp].pts) minp = i;
        if (valid && pics[i].pts <= clock + 0.02 && (best < 0 || pics[i].pts > pics[best].pts)) best = i;
    }
    if (best < 0 && minp >= 0) {
        if (cur_pic < 0) best = minp;                                    /* primer cuadro: mostrarlo ya */
        else if (valid && pics[minp].pts > clock + 2.5) best = minp;     /* salto de tiempo */
        else if (!has_audio && !anchor_ok) best = minp;
        /* el reloj del audio no avanza (DSP sin datos): seguir con reloj de pared */
        else if (has_audio && (starved || !valid) && ticks_to_millisecs(now0 - rd_u64(&last_show_t)) > 700) best = minp;
    }
    if (best >= 0) {
        if (!has_audio && (!anchor_ok || fabs(pics[best].pts - clock) > 2.5)) { { u32 l = IRQ_Disable(); anchor_pts = pics[best].pts; anchor_t = gettime(); IRQ_Restore(l); } anchor_ok = 1; }
        for (i = 0; i < NPIC; i++)
            if (i != best && pic_state[i] == P_READY && pics[i].pts <= pics[best].pts) { pic_state[i] = P_FREE; st.skip++; }
        if (pstate == TP_PLAYING && !paused) {
            double dp = st_last_pts >= 0 ? pics[best].pts - st_last_pts : 0;
            int gap = st_last_new ? (int)ticks_to_millisecs(now0 - st_last_new) : 0;
            if (dp > 0.005 && dp < 0.25 && gap > dp * 1500 + 8 && gap < 5000) { st.gap++; if (gap > st.gapmax) st.gapmax = gap; }
            if (valid) { int late = (int)((clock - pics[best].pts) * 1000); if (late > 80 && late < 5000) { st.late++; if (late > st.latemax) st.latemax = late; } }
            st.shown++;
        }
        st_last_pts = pics[best].pts; st_last_new = now0;
        if (cur_pic >= 0 && cur_pic != best) pic_state[cur_pic] = P_FREE;
        pic_state[best] = P_CUR;
        cur_pic = best;
        nshown++; fps_cnt++;
        wr_u64(&last_show_t, now0);
        if (pstate == TP_PLAYING) wait_pic = 0;
    }
    LWP_MutexUnlock(mtx);
    u64 now = gettime();
    if (pstate == TP_PLAYING && !paused) { int q = vq_count(); if (q < st.vqmin) st.vqmin = q; if (q > st.vqmax) st.vqmax = q; if (!st.t0) st.t0 = now; if (ticks_to_millisecs(now - st.t0) >= 10000) st_log(now); }
    if (!fps_t) fps_t = now;
    if (ticks_to_millisecs(now - fps_t) >= 1000) { fps_val = fps_cnt * 1000.0 / ticks_to_millisecs(now - fps_t); fps_cnt = 0; fps_t = now; }
    return cur_pic >= 0 ? &pics[cur_pic] : NULL;
}

/* espera los hilos ya terminados y deja colas/decodificadores limpios (no toca la URL ni los limites) */
static volatile int tp_exiting = 0, tp_left = 0;   /* v1.6: salida de la app: nada de esperas sin limite */
static void pipeline_reset(void) {
    int i;
    {   /* no unirse a ciegas: esperar (acotado) a que los hilos terminen, cortando sus sockets */
        u64 t0 = gettime(), lastk = 0;
        guard_where("tp_stop: esperando hilos de video");
        while (!(net_done && dmx_done && vid_done) && ticks_to_millisecs(gettime() - t0) < (tp_exiting ? 3000u : 8000u)) {
            u64 now = gettime();
            /* v1.6: saliendo, los sockets ya se cortaron en tp_shutdown(); si algun hilo sigue, se corta de nuevo cada 250 ms
             * (antes la primera espera era de 1 s: era el paso mas lento de la salida, 1220 ms) */
            if (tp_exiting ? (!lastk || ticks_to_millisecs(now - lastk) > 250)
                           : (ticks_to_millisecs(now - t0) > 1000 && (!lastk || ticks_to_millisecs(now - lastk) > 2000))) { lastk = now; kill_socks("cerrando el video: hilo trabado"); }
            guard_beat(); usleep(2000);
        }
        if (!(net_done && dmx_done && vid_done)) dlog("player: hilos sin terminar tras 8 s (red %d demux %d video %d)", net_done, dmx_done, vid_done);
    }
    if (tp_exiting && !(net_done && dmx_done && vid_done)) { tp_left = (!net_done) + (!dmx_done) + (!vid_done); return; }   /* saliendo: no unirse a un hilo trabado */
    if (th_vid != LWP_THREAD_NULL) { LWP_JoinThread(th_vid, NULL); th_vid = LWP_THREAD_NULL; }
    if (th_dmx != LWP_THREAD_NULL) { LWP_JoinThread(th_dmx, NULL); th_dmx = LWP_THREAD_NULL; }
    if (th_net != LWP_THREAD_NULL) { LWP_JoinThread(th_net, NULL); th_net = LWP_THREAD_NULL; }
    voice_reset();
    sq_clear();
    sp_drain();
    while (vq_r != vq_w) { av_packet_free(&vq[vq_r]); vq_r = (vq_r + 1) % VQ_MAX; }
    vq_r = vq_w = 0; vq_needkey = clip_mode;   /* clip/VOD (buscar): arrancar en un cuadro clave */
    vq_bytes = 0; reopen_req = 0;
    if (vpar) avcodec_parameters_free(&vpar);
    for (i = 0; i < NPIC; i++) pic_state[i] = P_FREE;
    cur_pic = -1; anchor_ok = 0;
    net_eof = 0; pts_first_ok = 0;
    has_audio = has_video = 0; stream_w = stream_h = 0;
    fps_val = 0; fps_cnt = 0; fps_t = 0;
}

static void mem_line(char *o, int sz) {
    struct mallinfo mi = mallinfo();
    u32 a1 = (u32)SYS_GetArena1Hi() - (u32)SYS_GetArena1Lo(), a2 = (u32)SYS_GetArena2Hi() - (u32)SYS_GetArena2Lo();
    /* v1.6: el malloc de libogc consume la MEM1 PRIMERO y despues desborda a la MEM2, asi que "sin reservar MEM1" baja a
       unos KB apenas arranca la app y es lo esperado; el margen real es MEM1+MEM2 sin reservar (total). */
    snprintf(o, sz, "heap usado %d KB libre-en-heap %d KB | sin reservar MEM1 %lu KB MEM2 %lu KB (total %lu KB)",
             mi.uordblks >> 10, mi.fordblks >> 10, (unsigned long)(a1 >> 10), (unsigned long)(a2 >> 10), (unsigned long)((a1 + a2) >> 10));
}

static void wd_restart(const char *why) {
    char ml[160];
    n_restart++; restart_streak++;
    mem_line(ml, sizeof(ml));
    dlog("VIGILANTE: reinicio #%d (seguidos %d): %s | seg ok %d fallos %d http %ld | %s",
         n_restart, restart_streak, why, n_seg_ok, n_seg_fail, last_code, ml);
    if (restart_streak >= 2 && lim_h && !lowq && cur_vmode != VM_AUDIO) { lowq = 1; dlog("VIGILANTE: sigo en 160p (modo liviano)"); }
    if (restart_streak > 1) snprintf(pstatus, sizeof(pstatus), T("Reconectando... (%s, intento %d)"), T(why), restart_streak);
    else snprintf(pstatus, sizeof(pstatus), T("Reconectando... (%s)"), T(why));
    abort_req = 1;
    wd_phase = 1; wd_t = gettime();
    pstate = TP_CONNECTING;
}

static void wd_tick(void) {
    u64 now = gettime();
    prio_adapt();   /* v1.8.4 */
    if (wd_phase == 1) {
        /* esperar que los 3 hilos terminen (abort_req) sin congelar la pantalla */
        u32 backoff = restart_streak <= 1 ? 500 : (restart_streak >= 8 ? 15000 : 2000 * (restart_streak - 1));
        if (!net_done && ticks_to_millisecs(now - wd_t) > 4000) {   /* hilo de red trabado en un recv() */
            kill_socks("el hilo de red no responde");
            wd_t = now - (u64)secs_to_ticks(2);   /* reintentar el corte cada ~2 s */
            return;
        }
        if (!(net_done && dmx_done && vid_done) || ticks_to_millisecs(now - wd_t) < backoff) return;
        pipeline_reset();
        abort_req = 0; perr[0] = 0;
        pstate = TP_CONNECTING;
        { u64 t = gettime(); play_t0 = restart_ok_t = t; wr_u64(&last_seg_t, t); wr_u64(&last_show_t, t); wr_u64(&last_clk_move, t); } err_t = 0;
        wd_phase = 0;
        if (!start_threads()) { snprintf(perr, sizeof(perr), T("No se pudieron crear los hilos.")); pstate = TP_ERROR; fatal_err = 1; }
        return;
    }
    if (ticks_to_millisecs(now - wd_log_t) >= 10000) {
        char ml[160];
        wd_log_t = now; mem_line(ml, sizeof(ml));
        dlog("estado %d %s | %s | %.1f fps mostrados %d decod %d desc %d | segs %d/%d fallos, ultimo %u ms seq %lld | colas seg %d (%d KB) vq %d (%d KB) audio %d/%d blq%s reanud %d colchon %d blq boost %d | red %lld KB | renov %d baja %d reinicios %d | %s",
             pstate, pstate == TP_ERROR ? perr : "", variant_info, fps_val, nshown, nframes, ndropped,
             n_seg_ok, n_seg_fail, (unsigned)last_seg_ms, (long long)rd_u64((volatile u64 *)&cur_seq), sq_count, sq_bytes >> 10, vq_count(), vq_bytes >> 10,
             full_blocks(), NBLK, starved ? T(" SIN AUDIO") : "", st_rebuf, rebuf_tgt, prio_boost, (long long)rd_u64((volatile u64 *)&net_bytes) >> 10, n_refresh, n_downgrade, n_restart, ml);
        { static int said = 0; if (n_sock_kill != said) { said = n_sock_kill; dlog("sockets cortados por el vigilante: %d", n_sock_kill); } }
    }
    {   /* v1.8.7: cortar solo el socket de lista o segmento colgado sin matar el keep-alive sano */
        u64 dl = rd_u64(&xfer_dl);
        if (dl && now > dl && ticks_to_millisecs(now - dl) > 100 && !net_done) {
            kill_list_socks("lista en vivo sin respuesta");
            wr_u64(&xfer_dl, 0);
        }
        u64 x0 = rd_u64(&xfer_t0), rx = rd_u64(&last_rx_t);
        if (xfer_seg_live && x0 && !net_done) {
            u32 lim = (rx > x0) ? (SEG_IDLE_LIVE_MS + 600u) : (SEG_TTFB_LIVE_MS + 600u);
            u64 ref = (rx > x0) ? rx : x0;
            if (now > ref && ticks_to_millisecs(now - ref) > lim) {
                kill_seg_socks("segmento en vivo sin datos");
                xfer_seg_live = 0;
            }
        } else if (x0 && now > x0 && !net_done) {
            u64 ref = rx > x0 ? rx : x0;
            if ((now > ref && ticks_to_millisecs(now - ref) > 12000) || (xfer_tmo > 0 && ticks_to_millisecs(now - x0) > (u32)(xfer_tmo + 6) * 1000)) {
                kill_socks("pedido colgado, sin datos");
                wr_u64(&xfer_t0, now); wr_u64(&last_rx_t, now);
            }
        }
    }
    if (pstate == TP_ERROR) {
        if (fatal_err) return;
        if (!err_t) { err_t = now; dlog("VIGILANTE: error '%s', reintento en 3 s", perr); return; }
        if (ticks_to_millisecs(now - err_t) >= 3000) wd_restart(N_("error de red"));
        return;
    }
    /* no se rinde (la red de la Wii puede volver en cualquier momento); a partir del
       8vo intento seguido reintenta cada ~15 s */
    u32 since_start = ticks_to_millisecs(now - play_t0);
    if (pstate == TP_CONNECTING || pstate == TP_BUFFERING) {
        if (since_start > 35000) wd_restart(N_("no arranca"));
        else { u64 ls0 = rd_u64(&last_seg_t); if (since_start > 20000 && now > ls0 && ticks_to_millisecs(now - ls0) > 20000) wd_restart(N_("no llegan segmentos")); }
        return;
    }
    if (pstate != TP_PLAYING) return;
    if (paused) { wr_u64(&last_show_t, now); wr_u64(&last_clk_move, now); wr_u64(&last_seg_t, now); return; }
    if (clip_mode) {
        /* corte al largo del clip (los segmentos del VOD duran 10 s y se pasan un poco) */
        int cv = 0; double cc = has_audio ? tp_clock(&cv) : 0;
        if (cv && pts_first_ok) { if (clip_dur > 0 && seek_base + (cc - pts_first) > clip_dur + 1.0) { dlog("clip: fin por duracion (%d s)", clip_dur); pstate = TP_ENDED; abort_req = 1; return; } }
        u32 np = ticks_to_millisecs(now - rd_u64(&last_show_t)), nk = ticks_to_millisecs(now - rd_u64(&last_clk_move));
        if (has_audio) { if (cv && fabs(cc - last_clk_val) > 0.05) { last_clk_val = cc; wr_u64(&last_clk_move, now); } }
        else wr_u64(&last_clk_move, now);
        if (net_eof && dmx_done && sq_count == 0 && vq_count() == 0 && (!has_video || np > 1500) && (!has_audio || nk > 1500)) { dlog("clip: fin"); pstate = TP_ENDED; return; }
        { u64 ls_a = rd_u64(&last_seg_t); if (!net_eof && now > ls_a && ticks_to_millisecs(now - ls_a) > 30000) { wd_restart(N_("no llegan segmentos")); return; } }
        return;
    }
    /* el reloj del audio avanza? */
    if (has_audio) {
        int v = 0; double c = tp_clock(&v);
        if (v && fabs(c - last_clk_val) > 0.05) { last_clk_val = c; wr_u64(&last_clk_move, now); }
    } else wr_u64(&last_clk_move, now);
    u64 ls = rd_u64(&last_seg_t);
    u32 no_seg = now > ls ? ticks_to_millisecs(now - ls) : 0;
    u32 no_pic = now > rd_u64(&last_show_t) ? ticks_to_millisecs(now - rd_u64(&last_show_t)) : 0;
    u32 no_clk = now > rd_u64(&last_clk_move) ? ticks_to_millisecs(now - rd_u64(&last_clk_move)) : 0;
    if (!net_eof && no_seg > 20000) { wd_restart(N_("no llegan segmentos")); return; }
    if (has_video && cur_vmode != VM_AUDIO && no_pic > 10000) { wd_restart(N_("video congelado")); return; }
    if (has_audio && no_clk > 10000) { wd_restart(N_("audio detenido")); return; }
    if (restart_streak && (no_pic < 2000 || !has_video) && ticks_to_millisecs(now - restart_ok_t) > 30000) {
        dlog("VIGILANTE: 30 s estable despues del reinicio");
        restart_streak = 0;
    }
}

/* llamado por el vigilante del hilo principal (guard.c) desde su propio hilo.
   1 = bajar la prioridad de red/demux/video por debajo de la UI (64); 0 = restaurar; 3 = cortar sockets. */
void tp_guard(int level) {
    if (level >= 1 && !guard_low) {
        guard_low = 1;
        if (th_net != LWP_THREAD_NULL && !net_done) LWP_SetThreadPriority(th_net, 44);
        if (th_dmx != LWP_THREAD_NULL && !dmx_done) LWP_SetThreadPriority(th_dmx, 42);
        if (th_vid != LWP_THREAD_NULL && !vid_done) LWP_SetThreadPriority(th_vid, 40);
    } else if (level == 0 && guard_low) {
        guard_low = 0;
        prio_apply();
        if (th_vid != LWP_THREAD_NULL && !vid_done) LWP_SetThreadPriority(th_vid, PRIO_VID);
    }
    if (level >= 3) kill_socks("hilo principal trabado");
}
void tp_guard_info(char *o, int n) {
    snprintf(o, n, "video: estado %d fase %d hilos red%d/demux%d/video%d | decod %d mostrados %d | segs %d colas seg %d vq %d audio %d blq%s | red %lld KB",
             pstate, wd_phase, !net_done, !dmx_done, !vid_done, nframes, nshown, n_seg_ok, sq_count, vq_count(), full_blocks(), starved ? T(" SIN AUDIO") : "", (long long)rd_u64((volatile u64 *)&net_bytes) >> 10);
}

static int start_threads(void) {
    net_done = dmx_done = vid_done = 0;
    prio_boost = 0;
    if (LWP_CreateThread(&th_net, net_thread, NULL, NULL, 128 * 1024, PRIO_NET) < 0) { th_net = LWP_THREAD_NULL; net_done = dmx_done = vid_done = 1; return 0; }
    if (LWP_CreateThread(&th_dmx, dmx_thread, NULL, NULL, 256 * 1024, PRIO_DMX) < 0) { th_dmx = LWP_THREAD_NULL; dmx_done = vid_done = 1; abort_req = 1; return 0; }
    /* v1.8.1: principal 64 > video 56 > puntos 55 > demux/audio 54 > red 50 > chat 48 > avisos 40 > miniaturas 30 */
    /* v1.8.4: principal 64 > video 56 > demux/audio 54 > red 50 > chat 48 > puntos 46 > avisos 40 > miniaturas 30;
       con el colchon de audio bajo: red 58 > demux/audio 57 > video 56 (miniaturas 57 solo con el selector de emotes abierto) */
    if (LWP_CreateThread(&th_vid, vid_thread, NULL, NULL, 256 * 1024, PRIO_VID) < 0) { th_vid = LWP_THREAD_NULL; vid_done = 1; abort_req = 1; return 0; }
    return 1;
}

void tp_stop(void) {
    if (!keep_clip) { clip_mode = 0; vod_mode = 0; clip_src[0] = 0; }
    if (pstate != TP_IDLE || th_net != LWP_THREAD_NULL)
        dlog("player: stop (mostrados %d, reinicios %d, renov %d)", nshown, n_restart, n_refresh);
    abort_req = 1;
    pipeline_reset();
    pstate = TP_IDLE; abort_req = 0; wd_phase = 0;
    paused = 0; pause_seen = 0; live_delay = 0; seek_target = seek_disp = -1; seek_base = skip_rel = 0; vod_total = 0;
    nframes = ndropped = nshown = 0; wait_pic = 1; wait_t = gettime();
    wr_u64((volatile u64 *)&net_bytes, 0); variant_info[0] = 0; pstatus[0] = 0;
}

/* v1.6: salida de la app. tp_stop() espera (acotado) a los hilos de red/demux/video cortando sus sockets; si alguno
 * sigue trabado no lo une (antes quedaba un LWP_JoinThread sin limite y "Saliendo..." no terminaba). Despues cierra el
 * audio (ASND_End) para que SYS_ResetSystem/__dsp_shutdown no encuentre el DSP con una voz activa. */
/* v1.6: lo primero de la salida: los hilos de video empiezan a cerrarse mientras se detienen imagenes, catalogo y chat
 * (el hilo de red suele estar dentro de un recv(); antes se lo cortaba recien tras 1 s de espera). */
void tp_shutdown_begin(void) {
    tp_exiting = 1; abort_req = 1;
    kill_socks("salida");
}
int tp_shutdown(void) {
    tp_left = 0;
    tp_shutdown_begin();
    tp_stop();
    ASND_StopVoice(0);
    ASND_End();
    return tp_left;
}

void tp_set_limits(int max_h, const char *api) {
    lim_h = max_h;
    snprintf(refresh_api, sizeof(refresh_api), "%s", api ? api : "");
}

int tp_play_clip(const char *playlist, int dur_s) {
    char *c = playlist ? strdup(playlist) : NULL;
    if (!c) return 0;
    tp_stop();
    free(clip_pl); clip_pl = c; clip_dur = dur_s; clip_src[0] = 0; vod_mode = 0;
    lim_h = 360; refresh_api[0] = 0;
    clip_mode = 1; clip_c0 = -1; keep_clip = 1;
    int ok = tp_play("mem:clip", VM_AUTO);
    keep_clip = 0;
    return ok;
}
int tp_play_vod(const char *variant_url, int dur_s) {
    if (!variant_url || strncmp(variant_url, "https://", 8)) return 0;
    tp_stop();
    free(clip_pl); clip_pl = NULL; clip_dur = dur_s; vod_mode = 1;
    snprintf(clip_src, sizeof(clip_src), "%s", variant_url);
    lim_h = 360; refresh_api[0] = 0;
    clip_mode = 1; clip_c0 = -1; keep_clip = 1;
    int ok = tp_play(clip_src, VM_AUTO);
    keep_clip = 0;
    return ok;
}
int tp_play(const char *url, int vmode) {
    tp_stop();
    perr[0] = 0;
    cur_vmode = vmode;
    n_refresh = 0; n_downgrade = 0;
    n_restart = restart_streak = 0; lowq = 0; n_sock_kill = 0; fatal_err = 0; refresh_hist_n = 0;
    n_seg_ok = n_seg_fail = 0; last_seg_ms = 0; wr_u64((volatile u64 *)&cur_seq, (u64)-1LL); err_t = 0; last_clk_val = -1;
    snprintf(purl, sizeof(purl), "%s", url);
#ifdef STRESSTEST
    {
        char b[200];
        if (sh_cfg_read("stress-url.txt", b, sizeof(b))) {
            snprintf(purl, sizeof(purl), "%s/master.m3u8", b);
            snprintf(refresh_api, sizeof(refresh_api), "%s/api/channel", b);
            dlog("STRESSTEST: proxy local %s", b);
        }
    }
#endif
    {
        char h[96]; dlog_host(purl, h, sizeof(h));
        dlog("player: play %s (limite %dp, renovable %d, modo %d, audio %d blq = %.1f s en %s, arranque %d blq)", h, lim_h, refresh_api[0] != 0, vmode,
             NBLK, NBLK * BLKFR / 48000.0, ring_mem2 ? "MEM2" : "heap", start_target());
        wr_u64(&last_starve_ms, 0); starve_streak = 0;
        wait_pic = 1; wait_t = gettime();
    }
    pstate = TP_CONNECTING;
    { u64 t = gettime(); play_t0 = restart_ok_t = wd_log_t = t; wr_u64(&last_seg_t, t); wr_u64(&last_show_t, t); wr_u64(&last_clk_move, t); }
    if (!sh_net_ready()) { snprintf(perr, sizeof(perr), T("La red no está disponible.")); pstate = TP_ERROR; return 0; }
    if (!start_threads()) {
        snprintf(perr, sizeof(perr), T("No se pudieron crear los hilos.")); pstate = TP_ERROR; fatal_err = 1; return 0;
    }
    return 1;
}

int tp_state(void) { return pstate; }
const char *tp_error(void) { return perr; }
const char *tp_status(void) {
    static char s[96];
    switch (pstate) {
    case TP_IDLE: return T("Detenido");
    case TP_CONNECTING: return pstatus[0] ? pstatus : T("Conectando...");
    case TP_BUFFERING: {
        if (paused) return T("En pausa");
        int fb = full_blocks();
        snprintf(s, sizeof(s), T("Cargando %d%%"), has_audio ? (fb * 100 / start_target() > 99 ? 99 : fb * 100 / start_target()) : 50);
        return s; }
    case TP_PLAYING:
        if (has_video && cur_vmode != VM_AUDIO && rd_u64(&last_show_t) && ticks_to_millisecs(gettime() - rd_u64(&last_show_t)) > 3000) return T("Esperando video...");
        if (paused) return T("En pausa");
        if (seek_disp >= 0) return T("Buscando...");
        return clip_mode ? (vod_mode ? T("Reproduciendo VOD") : T("Reproduciendo clip")) : (live_delay >= 2 ? T("Detr\xc3\xa1s del vivo") : T("En vivo"));
    case TP_ERROR: return T("Error");
    case TP_ENDED: return vod_mode ? T("Fin del VOD") : T("Fin del clip");
    }
    return "";
}
void tp_set_volume(int v) {
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    volume = v;
    if (voice_on) ASND_ChangeVolumeVoice(0, v, v);
}
int tp_volume(void) { return volume; }
int tp_has_video(void) { return has_video; }
int tp_net_low(void) {
    if (clip_mode || (pstate != TP_PLAYING && pstate != TP_BUFFERING && pstate != TP_CONNECTING)) return 0;
    return starved || (has_audio ? full_blocks() < LB_BOOST_LOW : sq_count < 2);
}
int tp_has_audio(void) { return has_audio; }
int tp_vmode(void) { return cur_vmode; }
const char *tp_mode_text(void) {
    if (cur_vmode == VM_AUDIO) return T("Solo audio");
    if (pstate == TP_PLAYING && !has_video) return T("Solo audio (sin video)");
    if (lim_h) return cur_h && cur_h < 300 ? T("Video 160p (liviano)") : T("Video 360p");
    if (stream_w * stream_h > 640 * 368 || !sd_stream) return T("Video HD reducido");
    return T("Video completo");
}
float tp_audio_level(void) { return voice_on ? alevel : 0; }
double tp_fps(void) { return fps_val; }
int tp_frames(void) { return nframes; }
int tp_dropped(void) { return ndropped; }
long long tp_bytes(void) { return (long long)rd_u64((volatile u64 *)&net_bytes); }
void tp_stats(char *o, int sz) {
    snprintf(o, sz, T("%s%s%dx%d  %.0f fps  buf %.1fs  red %lld KB  desc %d%s"),
             variant_info, variant_info[0] ? " | " : "", stream_w, stream_h, fps_val,
             full_blocks() * BLKFR / 48000.0, (long long)rd_u64((volatile u64 *)&net_bytes) >> 10, ndropped, n_refresh ? T("  token renovado") : "");
    if (n_restart) { int l = strlen(o); snprintf(o + l, sz > l ? sz - l : 0, T("  reconexiones %d"), n_restart); }
}

/* ================================================================== interfaz nueva: pausa / vivo / buscar */
int tp_paused(void) { return paused; }
void tp_pause(int on) {
    on = !!on;
    if (on == paused || pstate == TP_IDLE || pstate == TP_ERROR || pstate == TP_ENDED) return;
    if (on) {
        int v = 0; pause_clk = tp_clock(&v); pause_clk_ok = v; pause_t0 = gettime();
        if (voice_on) ASND_PauseVoice(0, 1);
        paused = 1; pause_seen = 1;
        dlog("player: pausa (%.1f s)", pause_clk);
    } else {
        u64 now = gettime(), dt = now - pause_t0;
        if (!clip_mode) live_delay += ticks_to_microsecs(dt) / 1e6;
        { u32 l = IRQ_Disable(); clk_t0 += dt; anchor_t += dt; IRQ_Restore(l); }   /* v1.8.7 r3: sin interrupciones en medio del += de 64 bits */
        wr_u64(&last_show_t, now); wr_u64(&last_clk_move, now); wr_u64(&last_seg_t, now); wr_u64(&unpause_t, now);
        paused = 0;
        if (voice_on) ASND_PauseVoice(0, 0);
        dlog("player: reanudar (detras del vivo %.0f s)", live_delay);
    }
}
static void soft_restart(const char *st) {
    if (pstate == TP_IDLE) return;
    if (paused) { paused = 0; if (voice_on) ASND_PauseVoice(0, 0); }
    snprintf(pstatus, sizeof(pstatus), "%s", st);
    abort_req = 1; wd_phase = 1; wd_t = gettime() - (u64)secs_to_ticks(1); pstate = TP_CONNECTING; fatal_err = 0;
    wait_pic = 1; wait_t = gettime();
}
/* interfaz nueva: indicador de carga sobre el video mientras abre o busca, hasta el primer cuadro nuevo */
int tp_waiting(void) {
    if (paused || pstate == TP_IDLE || pstate == TP_ERROR || pstate == TP_ENDED) return 0;
    if (pstate == TP_CONNECTING || pstate == TP_BUFFERING) return 1;
    if (seek_disp >= 0) { tp_position(); if (seek_disp >= 0) return 1; }
    /* sin el primer cuadro nuevo todavia: indicador (y no "Solo audio", que al buscar al final de un VOD aparecia un
     * instante); si a los 6 s sigue sin pista de video, es de verdad solo audio */
    return wait_pic && cur_vmode != VM_AUDIO && (has_video || ticks_to_millisecs(gettime() - wait_t) < 6000);
}
double tp_live_delay(void) {
    double d = live_delay;
    if (paused && !clip_mode) d += ticks_to_microsecs(gettime() - pause_t0) / 1e6;
    return d;
}
void tp_go_live(void) {
    if (clip_mode) return;
    live_delay = 0; pause_seen = 0;
    soft_restart(T("Volviendo al vivo..."));
    dlog("player: volver al vivo");
}
double tp_duration(void) { return clip_mode ? (clip_dur > 0 ? clip_dur : vod_total) : 0; }
double tp_position(void) {
    if (!clip_mode) return 0;
    double tot = tp_duration();
    if (seek_disp >= 0) {
        int v = 0; double c = tp_clock(&v);
        if (pstate == TP_PLAYING && v && pts_first_ok && c >= pts_first + skip_rel - 0.5) seek_disp = -1;
        else return seek_disp;
    }
    if (pstate == TP_ENDED) return tot;
    int v = 0; double c = tp_clock(&v);
    if (!v || !pts_first_ok) return seek_base + skip_rel;
    double p = seek_base + (c - pts_first);
    if (p < 0) p = 0;
    if (tot > 0 && p > tot) p = tot;
    return p;
}
void tp_seek(double t) {
    if (!clip_mode || pstate == TP_IDLE) return;
    double tot = tp_duration();
    if (t < 0) t = 0;
    if (tot > 1 && t > tot - 1) t = tot - 1;
    seek_disp = t; seek_target = t; seek_base = t; skip_rel = 0;
    soft_restart(T("Buscando..."));
    dlog("player: buscar %.1f s (de %.0f)", t, tot);
}
/* calidad: 0 automatica (hasta el limite), 1 liviana (160p), 2 solo audio */
void tp_set_quality(int q) {
    double pos = clip_mode ? tp_position() : 0;
    lowq = q == 1; cur_vmode = q == 2 ? VM_AUDIO : VM_AUTO;
    if (clip_mode) tp_seek(pos);
    else { live_delay = 0; soft_restart(T("Cambiando calidad...")); }
    dlog("player: calidad %d", q);
}
int tp_quality(void) { return cur_vmode == VM_AUDIO ? 2 : (lowq ? 1 : 0); }
