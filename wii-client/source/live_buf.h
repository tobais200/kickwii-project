/*
 * live_buf.h - v1.8.4: reglas del colchon del directo (KickWii), sin dependencias de la Wii para poder probarlas en la PC.
 *
 * Todo en "bloques" de audio de LB_BLKFR muestras a 48 kHz (42,7 ms), igual que el anillo de tvplayer.c.
 *   - arranque: esperar LB_START_BLK (~3 s) antes de dar sonido (antes 1,5 s)
 *   - corte por falta de audio: reanudar con un colchon que crece si los cortes se repiten (3 s, 4 s, 5 s, 6 s)
 *   - red por delante: cuantos segmentos comprimidos se guardan en la cola (antes 3 fijos)
 *   - borde del vivo: desde que segmento arrancar (mas atras = mas colchon antes de alcanzar el borde)
 *   - prioridades: subir red/demux por encima del video solo cuando el colchon de audio esta bajo
 */
#ifndef LIVE_BUF_H
#define LIVE_BUF_H

#define LB_BLKFR        2048
#define LB_RATE         48000
#define LB_START_BLK    60     /* ~2,56 s */
#define LB_REBUF_BASE   58     /* ~2,47 s tras el primer corte */
#define LB_REBUF_STEP   18     /* +0,77 s por cada corte repetido */
#define LB_REBUF_MAX    105    /* ~4,48 s */
#define LB_BOOST_LOW    94     /* < ~4,0 s de audio por delante: red/demux por encima del video */
#define LB_BOOST_HIGH   164    /* > ~7,0 s: prioridades normales otra vez */

/* bloques que equivalen a ms milisegundos */
int lb_blocks_for_ms(int ms);

/* bloques a juntar antes de empezar a sonar (nunca mas de lo que entra en un anillo de nblk bloques) */
int lb_start_target(int nblk);

/* colchon para reanudar tras un corte.
 *   now_ms        : momento del corte
 *   last_starve_ms: momento del corte anterior (0 = ninguno; si fue hace menos de window_ms se considera repetido)
 *   streak        : cortes repetidos seguidos hasta ahora (entrada/salida)
 *   nblk          : bloques del anillo */
int lb_rebuf_target(unsigned long now_ms, unsigned long last_starve_ms, int *streak, int nblk, unsigned long window_ms);

/* si tras un corte el colchon no se llena y el audio ya se quedo otra vez sin datos, esperar para siempre no sirve:
 * devuelve 1 si hay que reanudar igual (pasaron giveup_ms desde que se junto algo, o ya no llegan datos). */
int lb_rebuf_giveup(int have_blocks, unsigned long waited_ms, unsigned long giveup_ms, int no_more_data);

/* segmentos comprimidos que se guardan por delante en la cola (en vivo) */
int lb_seg_queue_limit(int live, int td);

/* cuantos segmentos detras del borde arrancar en vivo */
int lb_live_back(int td, int nseg);

/* prioridades adaptativas: 1 = subir red/demux, 0 = normales, -1 = dejar como esta (histeresis) */
int lb_boost_decision(int boosted, int playing, int audio_blocks, int starved, int net_done);

#endif
