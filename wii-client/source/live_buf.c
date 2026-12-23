/* live_buf.c - ver live_buf.h */
#include "live_buf.h"

int lb_blocks_for_ms(int ms) {
    if (ms <= 0) return 0;
    return (int)(((long long)ms * LB_RATE + (long long)LB_BLKFR * 1000 - 1) / ((long long)LB_BLKFR * 1000));
}

static int fit_ring(int t, int nblk) {
    if (nblk > 0 && t > nblk - 4) t = nblk - 4;   /* dejar lugar para los bloques en manos del DSP */
    if (t < 1) t = 1;
    return t;
}

int lb_start_target(int nblk) {
    return fit_ring(LB_START_BLK, nblk);
}

int lb_rebuf_target(unsigned long now_ms, unsigned long last_starve_ms, int *streak, int nblk, unsigned long window_ms) {
    int s = streak ? *streak : 0;
    if (last_starve_ms && now_ms >= last_starve_ms && now_ms - last_starve_ms < window_ms) {
        if (s < 8) s++;
    } else {
        s = 0;
    }
    if (streak) *streak = s;
    {
        int t = LB_REBUF_BASE + s * LB_REBUF_STEP;
        if (t > LB_REBUF_MAX) t = LB_REBUF_MAX;
        return fit_ring(t, nblk);
    }
}

int lb_rebuf_giveup(int have_blocks, unsigned long waited_ms, unsigned long giveup_ms, int no_more_data) {
    if (no_more_data) return have_blocks > 0;
    return have_blocks > 0 && waited_ms >= giveup_ms;
}

int lb_seg_queue_limit(int live, int td) {
    if (!live) return 3;              /* clips/VOD: como antes */
    if (td <= 2) return 12;           /* Kick: segmentos de 2 s -> ~24 s comprimidos por delante */
    if (td <= 4) return 8;
    if (td <= 6) return 5;
    return 3;
}

int lb_live_back(int td, int nseg) {
    int back;
    if (td >= 8) back = 3;            /* antes 2 */
    else if (td <= 4) back = 8;       /* antes 5: con segmentos de 2 s, ~16 s detras del borde (antes ~10 s) */
    else back = 4;                    /* antes 3 */
    if (nseg > 0 && back > nseg - 1) back = nseg - 1;   /* no arrancar antes del primer segmento de la lista */
    if (back < 0) back = 0;
    return back;
}

int lb_boost_decision(int boosted, int playing, int audio_blocks, int starved, int net_done) {
    if (!playing || net_done) return boosted ? 0 : -1;
    if (!boosted && (starved || audio_blocks < LB_BOOST_LOW)) return 1;
    if (boosted && !starved && audio_blocks >= LB_BOOST_HIGH) return 0;
    return -1;
}
