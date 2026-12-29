/* test-live-buf.c - pruebas en PC (ASan/UBSan) de live_buf.c (colchon del directo, v1.8.4) y de un modelo
 * del anillo de audio + cola de segmentos de tvplayer.c con una red que se corta a ratos. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "live_buf.h"

static long checks = 0, fails = 0;
#define CK(x) do { checks++; if (!(x)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static void test_targets(void) {
    CK(lb_start_target(320) == 60);
    CK(lb_start_target(64) == 60);          /* anillo chico del heap: nunca mas de nblk-4 */
    CK(lb_start_target(0) == 60);
    int st = 0;
    /* primer corte: 3 s */
    CK(lb_rebuf_target(100000, 0, &st, 320, 30000) == 58 && st == 0);
    /* cortes repetidos dentro de 30 s: 4, 5, 6, 6 s */
    CK(lb_rebuf_target(110000, 100000, &st, 320, 30000) == 76 && st == 1);
    CK(lb_rebuf_target(120000, 110000, &st, 320, 30000) == 94 && st == 2);
    CK(lb_rebuf_target(130000, 120000, &st, 320, 30000) == 105 && st == 3);
    CK(lb_rebuf_target(140000, 130000, &st, 320, 30000) == 105 && st == 4);
    /* estable mas de 30 s: vuelve a 3 s */
    CK(lb_rebuf_target(200000, 140000, &st, 320, 30000) == 58 && st == 0);
    /* anillo chico */
    st = 5;
    CK(lb_rebuf_target(210000, 200000, &st, 64, 30000) == 60);
    /* reloj que retrocede: no cuenta como repetido */
    st = 3;
    CK(lb_rebuf_target(5000, 9000, &st, 320, 30000) == 58 && st == 0);

    CK(lb_rebuf_giveup(0, 20000, 8000, 0) == 0);    /* nada que reproducir: seguir esperando */
    CK(lb_rebuf_giveup(10, 7999, 8000, 0) == 0);
    CK(lb_rebuf_giveup(10, 8000, 8000, 0) == 1);
    CK(lb_rebuf_giveup(3, 10, 8000, 1) == 1);
    CK(lb_rebuf_giveup(0, 10, 8000, 1) == 0);
}

static void test_hls(void) {
    CK(lb_seg_queue_limit(1, 2) == 8);
    CK(lb_seg_queue_limit(1, 4) == 6);
    CK(lb_seg_queue_limit(1, 6) == 5);
    CK(lb_seg_queue_limit(1, 10) == 3);
    CK(lb_seg_queue_limit(0, 2) == 3);
    CK(lb_live_back(2, 20) == 5);
    CK(lb_live_back(4, 20) == 5);
    CK(lb_live_back(6, 20) == 4);
    CK(lb_live_back(10, 20) == 3);
    CK(lb_live_back(2, 5) == 3);     /* lista corta: deja >= 2 segmentos de margen */
    CK(lb_live_back(2, 1) == 0);
    CK(lb_live_back(2, 0) == 5);
    for (int td = 1; td <= 20; td++) for (int n = 0; n < 40; n++) {
        int b = lb_live_back(td, n);
        CK(b >= 0 && (n == 0 || b <= (n > 1 ? n - 1 : 0) || (n == 1 && b == 0)));
        CK(lb_seg_queue_limit(1, td) >= 3 && lb_seg_queue_limit(1, td) <= 12);
    }
}

static void test_boost(void) {
    CK(lb_boost_decision(0, 1, 50, 0, 0) == 1);
    CK(lb_boost_decision(0, 1, 150, 0, 0) == -1);
    CK(lb_boost_decision(0, 1, 150, 1, 0) == 1);     /* cortado: subir aunque el conteo diga otra cosa */
    CK(lb_boost_decision(1, 1, 100, 0, 0) == -1);    /* histeresis */
    CK(lb_boost_decision(1, 1, 170, 0, 0) == 0);
    CK(lb_boost_decision(1, 1, 170, 1, 0) == -1);
    CK(lb_boost_decision(1, 0, 0, 0, 0) == 0);       /* ya no esta reproduciendo */
    CK(lb_boost_decision(0, 0, 0, 0, 0) == -1);
    CK(lb_boost_decision(1, 1, 0, 1, 1) == 0);       /* hilo terminado */
    /* nunca oscila en cada bloque: subir < 94, bajar >= 164 */
    int b = 0, changes = 0;
    for (int k = 0; k < 2000; k++) {
        int blocks = 120 + (int)(50.0 * ((k / 37) % 2 ? 1 : -1)) + (k % 7);
        int d = lb_boost_decision(b, 1, blocks, 0, 0);
        if (d >= 0 && d != b) { changes++; b = d; }
    }
    CK(changes < 60);
}

/* ------------------------------------------------------------------ modelo del pipeline */
/* Modelo simplificado, en pasos de 1 bloque (42,67 ms):
 *  - servidor en vivo: publica un segmento de td s cada td s
 *  - red: baja segmentos en orden; cada segmento tarda dl_ms, y hay cortes de red (sin datos) en ventanas dadas
 *  - cola de segmentos comprimidos: hasta qlim segmentos
 *  - demux: pasa un segmento de la cola al anillo de audio si hay lugar (instantaneo por segmento, peor caso)
 *  - anillo: NBLK bloques; suena 1 bloque por paso; si se vacia -> corte; reanuda con el colchon
 *  Se comparan las reglas viejas (v1.8.3) y las nuevas (v1.8.4). */
typedef struct { int pauses, pause_ms, started_ms; } res_t;

static res_t simulate(int v184, unsigned seed, int cuts) {
    const int step_ms = 43;
    const int td = 2, seg_blocks = td * 1000 / step_ms;   /* ~46 bloques por segmento */
    int nblk =  v184 ? 320 : 192;
    int qlim = v184 ? lb_seg_queue_limit(1, td) : 3;
    int back = v184 ? lb_live_back(td, 30) : 5;
    int start_blk = v184 ? lb_start_target(nblk) : 36;
    long long published = 30;            /* segmentos publicados al empezar (numeros de secuencia) */
    long long next = published - back;   /* proximo a bajar */
    long long downloaded = 0;            /* segmentos en la cola */
    int audio = 0;                       /* bloques en el anillo */
    int playing = 0, starved = 0, tgt = 0;
    int dl_left = 0;                     /* ms que faltan para terminar el segmento en curso */
    int rebuf_tgt_cur = v184 ? LB_REBUF_BASE : 47;
    unsigned long last_starve = 0; int streak = 0;
    unsigned long starve_start = 0;
    res_t r = { 0, 0, -1 };
    /* cortes de red: 'cuts' cortes de 3-7 s repartidos */
    int cut_start[16], cut_len[16];
    for (int i = 0; i < cuts; i++) { seed = seed * 1103515245u + 12345u; cut_start[i] = 15000 + i * 25000 + (int)((seed >> 16) % 8000); seed = seed * 1103515245u + 12345u; cut_len[i] = 3000 + (int)((seed >> 16) % 4000); }
    long long pub_acc = 0;
    for (int t = 0; t < 400000; t += step_ms) {
        /* publicacion */
        pub_acc += step_ms;
        if (pub_acc >= td * 1000) { pub_acc -= td * 1000; published++; }
        int in_cut = 0;
        for (int i = 0; i < cuts; i++) if (t >= cut_start[i] && t < cut_start[i] + cut_len[i]) in_cut = 1;
        /* red */
        if (!in_cut && next < published && downloaded < qlim) {
            if (dl_left <= 0) {
                seed = seed * 1103515245u + 12345u;
                dl_left = 500 + (int)((seed >> 16) % 700);    /* 0,5-1,2 s por segmento de 2 s: Wi-Fi de la Wii con TLS */
            }
            dl_left -= step_ms;
            if (dl_left <= 0) { downloaded++; next++; dl_left = 0; }
        }
        if (next < published - 30) next = published - back;   /* se cayo de la lista: salto al vivo (no deberia pasar) */
        /* demux: un segmento por paso como maximo, si entra en el anillo */
        if (downloaded > 0 && audio + seg_blocks <= nblk - 2) { downloaded--; audio += seg_blocks; }
        /* reproduccion */
        if (!playing) {
            if (audio >= start_blk) { playing = 1; r.started_ms = t; }
            continue;
        }
        if (starved) {
            int ready = audio >= tgt;
            if (!ready && v184 && audio > 0 && (unsigned long)(t - starve_start) >= 8000) ready = 1;
            if (ready) starved = 0;
            else { r.pause_ms += step_ms; continue; }
        }
        if (audio > 0) audio--;
        if (audio == 0) {
            starved = 1; r.pauses++; starve_start = (unsigned long)t;
            if (v184) { rebuf_tgt_cur = lb_rebuf_target((unsigned long)t, last_starve, &streak, nblk, 30000); last_starve = t ? (unsigned long)t : 1; }
            tgt = rebuf_tgt_cur;
            if (tgt > nblk - 4) tgt = nblk - 4;
        }
    }
    return r;
}

static void test_model(void) {
    int old_p = 0, new_p = 0, old_ms = 0, new_ms = 0;
    for (unsigned s = 1; s <= 40; s++) {
        res_t a = simulate(0, s, 12), b = simulate(1, s, 12);
        old_p += a.pauses; new_p += b.pauses; old_ms += a.pause_ms; new_ms += b.pause_ms;
        CK(b.started_ms > 0 && b.started_ms < 25000);
    }
    printf("modelo: 40 corridas x 400 s con 12 cortes de red de 3-7 s cada una:\n");
    printf("  v1.8.3: %d cortes de audio, %d ms en pausa\n", old_p, old_ms);
    printf("  v1.8.4: %d cortes de audio, %d ms en pausa\n", new_p, new_ms);
    CK(new_p < old_p);
    CK(new_ms < old_ms);
    /* sin cortes de red, ninguna version debe cortar */
    int p0 = 0, p1 = 0;
    for (unsigned s = 1; s <= 10; s++) { p0 += simulate(0, s, 0).pauses; p1 += simulate(1, s, 0).pauses; }
    printf("modelo sin cortes de red: v1.8.3 %d, v1.8.4 %d cortes de audio\n", p0, p1);
    CK(p1 == 0);
}

int main(void) {
    test_targets();
    test_hls();
    test_boost();
    test_model();
    printf("live_buf: %ld checks, %ld fails\n", checks, fails);
    return fails ? 1 : 0;
}
