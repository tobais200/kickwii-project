/* test-aud-conv.c - pruebas en PC (ASan/UBSan) de aud_conv.c: cambios estereo<->mono, frecuencia y formato,
 * cuadros invalidos, salidas acotadas con canarios. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavutil/frame.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include "aud_conv.h"

static long checks = 0, fails = 0;
#define CK(x) do { checks++; if (!(x)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static AVFrame *mk(int fmt, int rate, int ch, int n) {
    AVFrame *f = av_frame_alloc();
    f->format = fmt; f->sample_rate = rate; f->nb_samples = n;
    av_channel_layout_default(&f->ch_layout, ch);
    if (av_frame_get_buffer(f, 0) < 0) { fprintf(stderr, "buffer\n"); exit(2); }
    int planar = av_sample_fmt_is_planar(fmt);
    for (int p = 0; p < (planar ? ch : 1); p++) memset(f->extended_data[p], 0x10, f->linesize[0]);
    return f;
}

/* convierte todo el cuadro; devuelve muestras de salida; revisa canarios */
#define CAN 64
static int drain(aconv_t *c, AVFrame *f, int cap, int *calls) {
    size_t total = (size_t)(cap + 2 * CAN) * 2;
    short *buf = malloc(total * sizeof(short));
    int tot = 0, n, k = 0;
    for (size_t i = 0; i < total; i++) buf[i] = (short)0x5A5A;
    while ((n = aconv_next(c, f, buf + CAN * 2, cap)) > 0) {
        CK(n <= cap);
        for (int i = 0; i < CAN * 2; i++) { CK(buf[i] == (short)0x5A5A); CK(buf[CAN * 2 + cap * 2 + i] == (short)0x5A5A); }
        tot += n;
        if (++k > 100000) { CK(0); break; }
    }
    CK(n <= 0);
    if (calls) *calls = k;
    free(buf);
    return tot;
}

static int expect(int n, int in_rate) { return (int)((long long)n * AC_RATE / in_rate); }

int main(void) {
    aconv_t c = { 0 };
    /* secuencia tipica de empalme: estereo 48k -> mono 48k -> estereo 44.1k -> mono 22.05k -> 5.1 -> estereo */
    struct { int fmt, rate, ch, n; } seq[] = {
        { AV_SAMPLE_FMT_FLTP, 48000, 2, 1024 }, { AV_SAMPLE_FMT_FLTP, 48000, 2, 1024 },
        { AV_SAMPLE_FMT_FLTP, 48000, 1, 1024 }, { AV_SAMPLE_FMT_FLTP, 48000, 1, 1024 },
        { AV_SAMPLE_FMT_FLTP, 44100, 2, 1024 }, { AV_SAMPLE_FMT_FLTP, 22050, 1, 1024 },
        { AV_SAMPLE_FMT_FLTP, 48000, 6, 1024 }, { AV_SAMPLE_FMT_S16, 48000, 2, 1024 },
        { AV_SAMPLE_FMT_S16P, 32000, 1, 1024 }, { AV_SAMPLE_FMT_FLT, 96000, 2, 1024 },
        { AV_SAMPLE_FMT_FLTP, 48000, 2, 1024 },
    };
    int prev_key = -1, rebuilt = 0;
    for (size_t i = 0; i < sizeof seq / sizeof seq[0]; i++) {
        AVFrame *f = mk(seq[i].fmt, seq[i].rate, seq[i].ch, seq[i].n);
        CK(aconv_begin(&c, f) == 0);
        int key = seq[i].fmt * 1000000 + seq[i].rate * 10 + seq[i].ch;
        if (i && key != prev_key) { CK(c.rebuilt == 1); rebuilt++; } else if (i) CK(c.rebuilt == 0);
        prev_key = key;
        int got = drain(&c, f, 8192, NULL);
        int exp = expect(seq[i].n, seq[i].rate);
        CK(got >= exp - 64 && got <= exp + 64);
        av_frame_free(&f);
    }
    CK(rebuilt >= 8);
    aconv_free(&c);
    CK(c.swr == NULL);

    /* capacidades chicas: la salida se parte en varias llamadas sin escribir fuera */
    for (int cap = 135; cap <= 600; cap += 7)   /* cap > 64 + margen: con menos aconv_next devuelve EINVAL a proposito */ {
        AVFrame *f = mk(AV_SAMPLE_FMT_FLTP, 44100, 1, 1024);
        CK(aconv_begin(&c, f) == 0);
        int calls = 0;
        int got = drain(&c, f, cap, &calls);
        int exp = expect(1024, 44100);
        CK(got >= exp - 64 && got <= exp + 64);
        CK(calls >= 1);
        av_frame_free(&f);
    }

    /* fuzz: formatos al azar, incluyendo cambios seguidos */
    unsigned seed = 12345;
    int fmts[] = { AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P, AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_S32P };
    int rates[] = { 8000, 11025, 22050, 32000, 44100, 48000, 96000 };
    for (int k = 0; k < 3000; k++) {
        seed = seed * 1103515245u + 12345u; int fmt = fmts[(seed >> 16) % 5];
        seed = seed * 1103515245u + 12345u; int rate = rates[(seed >> 16) % 7];
        seed = seed * 1103515245u + 12345u; int ch = 1 + (int)((seed >> 16) % 6);
        seed = seed * 1103515245u + 12345u; int n = 64 + (int)((seed >> 16) % 2000);
        AVFrame *f = mk(fmt, rate, ch, n);
        int r = aconv_begin(&c, f);
        CK(r == 0);
        if (r == 0) {
            int got = drain(&c, f, 8192, NULL);
            int exp = expect(n, rate);
            if (!(got >= exp - 128 && got <= exp + 128)) { CK(0); }
            else checks++;
        }
        av_frame_free(&f);
    }

    /* cuadros invalidos: se rechazan sin leer nada */
    {
        AVFrame *f = mk(AV_SAMPLE_FMT_FLTP, 48000, 2, 1024);
        /* mono planar que dice 2 canales pero sin el segundo plano: el caso del cuelgue */
        uint8_t *saved = f->extended_data[1];
        f->extended_data[1] = NULL;
        CK(aconv_begin(&c, f) < 0);
        f->extended_data[1] = saved;
        f->nb_samples = 0; CK(aconv_begin(&c, f) < 0); f->nb_samples = 1024;
        f->sample_rate = 1000; CK(aconv_begin(&c, f) < 0); f->sample_rate = 48000;
        f->ch_layout.nb_channels = 0; CK(aconv_begin(&c, f) < 0); f->ch_layout.nb_channels = 2;
        f->ch_layout.nb_channels = 9; CK(aconv_begin(&c, f) < 0); f->ch_layout.nb_channels = 2;
        /* despues de un cuadro invalido, uno valido sigue andando */
        CK(aconv_begin(&c, f) == 0);
        CK(drain(&c, f, 8192, NULL) > 900);
        av_frame_free(&f);
    }
    aconv_free(&c);
    aconv_free(&c);   /* doble liberacion segura */

    printf("aud_conv: %ld checks, %ld fails\n", checks, fails);
    return fails ? 1 : 0;
}
