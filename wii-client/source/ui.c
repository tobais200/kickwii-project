/*
 * ui.c - capa de interfaz grafica: botones, paneles, puntero, teclado en
 * pantalla, listas, visor de texto, confirmaciones y pantalla de espera.
 * Estilo oscuro de kick.com con acento verde #53FC18, apto para el puntero (KickWii, no oficial).
 * Todo el arte es propio (primitivas de gfx.c).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include <ogc/lwp.h>
#include "tv.h"
#include "wii_fx.h"
#include "wii_home.h"
#include "emote_text.h"
#include "guard.h"
#include "mem2.h"
#include "dlog.h"
#define KB_MEM2_ALLOC kickwii_mem2_alloc

int ui_quit = 0;
ui_frame_t UI;
static void (*backdrop_fn)(void) = NULL;
static lwp_t ui_owner = LWP_THREAD_NULL;
static int backdrop_suspended = 0;
void ui_backdrop_suspend(int on) { backdrop_suspended = on != 0; }
static int busy_on = 0;
static int overlay_depth = 0;
void ui_overlay_enter(void) { overlay_depth++; }
static u64 overlay_left_t = 0;
void ui_overlay_leave(void) { if (overlay_depth > 0) overlay_depth--; overlay_left_t = gettime(); }
int  ui_overlay_recent(int ms) { return overlay_left_t && ticks_to_millisecs(gettime() - overlay_left_t) < (u32)ms; }
int  ui_overlay_open(void) { return overlay_depth > 0; }
static char busy_title[80], busy_msg[220];
static u64 busy_last = 0;
static int anim = 0;

void ui_set_backdrop(void (*fn)(void)) {
    if (ui_owner == LWP_THREAD_NULL) ui_owner = LWP_GetSelf();
    backdrop_fn = fn;
}

/* v1.6: HOME en CUALQUIER capa (teclado, listas, QR, selector de emotes, cuenta...) es SALIR: se marca ui_quit (main usa el
 * mismo indicador como "quit") y todas las capas terminan por el bucle principal -> una sola salida ordenada. in_home_latch
 * es el HOME que se comio un pedido de red cancelado dentro de la capa. */
/* v1.6 (ronda 3): ui_begin corre en cada cuadro de TODAS las capas (teclados, listas, QR, selector de emotes, cuenta) y del
 * bucle principal, siempre en el hilo principal: aca tambien se vuelca el registro (dlog_flush(0) solo escribe cada ~2 s, igual
 * que el bucle principal), asi lo anotado dentro de una capa llega a log.txt aunque la capa quede abierta mucho rato. */
void ui_begin(u32 down) { UI.down = down; UI.consumed = 0; busy_on = 0; anim++; wii_fx_tick(); if ((down & WPAD_BUTTON_HOME) || in_home_latch) ui_quit = 1; dlog_flush(0); }

/* v1.8.2: registro de las zonas que pregunta ui_hover mientras se dibuja el reproductor. Con eso el
 * reproductor sabe, sin redibujar nada, si mover el puntero cambia algun resalte (boton, chip, barra):
 * si no cambia ninguno, el puntero se mueve solo (capa aparte), tambien sobre la banda y el chat. */
#define HREC_MAX 96
static struct { short x, y, w, h; unsigned char tag, track; } hrec[HREC_MAX] KW_MEM2_BSS("ui_hrec");   /* MEM2: nada de MEM1 */
static int hrec_n = 0, hrec_on = 0, hrec_tag = 0, hrec_over = 0;
void ui_hrec_start(int tag) {
    if (tag < 0) { hrec_n = 0; hrec_over = 0; tag = 0; }
    else { int k = 0; for (int i = 0; i < hrec_n; i++) if (hrec[i].tag != tag) hrec[k++] = hrec[i]; hrec_n = k; }
    hrec_tag = tag; hrec_on = 1;
}
void ui_hrec_tag(int tag) { hrec_tag = tag; }
void ui_hrec_stop(void) { hrec_on = 0; }
void ui_hrec_track(void) { if (hrec_on && hrec_n > 0) hrec[hrec_n - 1].track = 1; }
/* 0: ningun resalte cambia; 1: cambia alguno (b*: rectangulo que los cubre); 3: cambia una zona que sigue al puntero;
 * 4: no se pudieron anotar todas las zonas (hay que repintar todo) */
int ui_hrec_changed(int ov, int ox, int oy, int nv, int nx, int ny, int *bx0, int *by0, int *bx1, int *by1) {
    int r = 0, x0 = 1 << 20, y0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
    if (hrec_over) r = 4;
    for (int i = 0; i < hrec_n && r < 3; i++) {
        int x = hrec[i].x, y = hrec[i].y, w = hrec[i].w, h = hrec[i].h;
        int a = ov && ox >= x && ox < x + w && oy >= y && oy < y + h;
        int b = nv && nx >= x && nx < x + w && ny >= y && ny < y + h;
        if (hrec[i].track && (a != b || (b && (ox != nx || oy != ny)))) { r = 3; break; }
        if (a != b) {
            r = 1;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x + w > x1) x1 = x + w;
            if (y + h > y1) y1 = y + h;
        }
    }
    if (bx0) { *bx0 = x0; *by0 = y0; *bx1 = x1; *by1 = y1; }
    return r;
}
int ui_hover(int x, int y, int w, int h) {
    if (hrec_on) {
        if (hrec_n < HREC_MAX) { hrec[hrec_n].x = x; hrec[hrec_n].y = y; hrec[hrec_n].w = w; hrec[hrec_n].h = h; hrec[hrec_n].tag = hrec_tag; hrec[hrec_n].track = 0; hrec_n++; }
        else hrec_over = 1;
    }
    return in_ptr.valid && in_ptr.x >= x && in_ptr.x < x + w && in_ptr.y >= y && in_ptr.y < y + h;
}

int ui_click(int x, int y, int w, int h) {
    if (UI.consumed || !(UI.down & WPAD_BUTTON_A) || !ui_hover(x, y, w, h)) return 0;
    UI.consumed = 1;
    wii_fx_play(WII_SFX_CLICK);
    wii_fx_rumble(45);
    return 1;
}

int ui_button(int x, int y, int w, int h, const char *label, int icon, int style, int focus) {
    int hov = ui_hover(x, y, w, h);
    int ease = wii_fx_ease(wii_fx_rect_id(x, y, w, h), hov || focus);
    int r = h / 2 > 10 ? 10 : h / 2;
    u32 bg = C_PANEL2, fg = C_TEXT;
    if (style == BS_ACCENT) bg = C_ACCENT;
    if (style == BS_GHOST) bg = C_PANEL;
    if (style == BS_ICON) r = h / 2;
    if (style == BS_ACCENT) fg = C_DARK;
    if (ease > 0) {
        u32 hot_bg = style == BS_ACCENT ? 0x8DFF6A : gfx_mix(bg, 0xFFFFFF, 46);
        bg = gfx_mix(bg, hot_bg, ease);
    }
    if (hov && (in_ptr.held & WPAD_BUTTON_A)) { y += 1; }
    gfx_rrect(x, y, w, h, r, bg, 255);
    wii_fx_gloss(x, y, w, h, r, style == BS_ACCENT ? 44 : 20 + (ease * 18) / 255);
    if (focus || ease > 12) gfx_rframe(x - 2, y - 2, w + 4, h + 4, r + 2, 2, style == BS_ACCENT ? 0xFFFFFF : C_ACCENT, focus ? 255 : (ease * 170) / 255);
    const Font *bf = &font_bold;
    int tw = label && label[0] ? gfx_text_w(bf, label) : 0;
    int isz = h * 9 / 20;
    int total = tw + (icon ? isz + (tw ? 8 : 0) : 0);
    if (tw && total > w - 6) {   /* long translated label: smaller font, then clip */
        bf = &font_small; tw = gfx_text_w(bf, label);
        total = tw + (icon ? isz + 8 : 0);
        if (total > w - 6) { tw -= total - (w - 6); total = w - 6; }
    }
    int px = x + (w - total) / 2;
    if (icon) { gfx_icon(icon, px + isz / 2, y + h / 2, isz, fg); px += isz + 8; }
    if (tw) gfx_text_fit(bf, px, y + (h - bf->line_h) / 2 + 1, label, fg, tw);
    return ui_click(x, y, w, h);
}

void ui_logo(int x, int y, int s) {
    /* icono propio estilo Kick: cuadrado verde con una "K" negra hecha con primitivas
       (no es el logo oficial) */
    int r = s / 5, t = s / 6 + 1;
    gfx_rrect(x, y, s, s, r, C_ACCENT, 255);
    gfx_rect(x + s * 26 / 100, y + s * 20 / 100, t, s * 60 / 100, C_DARK);
    gfx_line(x + s * 30 / 100 + t / 2, y + s / 2, x + s * 72 / 100, y + s * 22 / 100, t, C_DARK);
    gfx_line(x + s * 30 / 100 + t / 2, y + s / 2, x + s * 72 / 100, y + s * 78 / 100, t, C_DARK);
}

static void cursor_prims(int x, int y) {
    /* flecha propia: sombra + borde blanco + relleno de acento */
    gfx_tri(x + 2, y + 3, x + 2, y + 25, x + 18, y + 19, 0x000000);
    gfx_tri(x, y, x, y + 23, x + 17, y + 17, 0xFFFFFF);
    gfx_tri(x + 2, y + 5, x + 2, y + 18, x + 12, y + 15, C_ACCENT);
    gfx_line(x + 6, y + 18, x + 10, y + 26, 4, 0xFFFFFF);
}
/* v1.8.2: la flecha se rasteriza una sola vez (triangulos con 16 submuestras por pixel en coma flotante, antes en
 * cada cuadro que se movia el puntero) a un sprite premultiplicado: se dibuja sobre negro y sobre blanco, y de la
 * diferencia sale la cobertura de cada pixel. Despues cada cuadro es una mezcla de 26x34 pixeles, mismo resultado. */
#define CUR_W 26
#define CUR_H 34
#define CUR_OX 2
#define CUR_OY 2
static u32 cur_f[CUR_W * CUR_H] KW_MEM2_BSS("ui_curf"); static unsigned char cur_a[CUR_W * CUR_H] KW_MEM2_BSS("ui_cura"); static int cur_ok = 0;
static void cursor_build(void) {
    static u32 save[CUR_W * CUR_H] KW_MEM2_BSS("ui_cursave"), onb[CUR_W * CUR_H] KW_MEM2_BSS("ui_curonb");
    int x0, y0, x1, y1;
    gfx_get_clip(&x0, &y0, &x1, &y1);
    gfx_noclip();
    gfx_canvas_save(0, 0, CUR_W, CUR_H, save);
    gfx_rect(0, 0, CUR_W, CUR_H, 0x000000); cursor_prims(CUR_OX, CUR_OY);
    gfx_canvas_save(0, 0, CUR_W, CUR_H, onb);
    gfx_rect(0, 0, CUR_W, CUR_H, 0xFFFFFF); cursor_prims(CUR_OX, CUR_OY);
    for (int i = 0; i < CUR_W * CUR_H; i++) {
        u32 b = onb[i], w = canvas[(i / CUR_W) * SCR_W + i % CUR_W];
        int d = (int)((w >> 8) & 255) - (int)((b >> 8) & 255);   /* blanco - negro = 255 * (1 - cobertura) */
        d = d < 0 ? 0 : (d > 255 ? 255 : d);
        cur_a[i] = (unsigned char)(255 - d); cur_f[i] = b;
    }
    gfx_canvas_restore(0, 0, CUR_W, CUR_H, save);
    gfx_clip(x0, y0, x1 - x0, y1 - y0);
    cur_ok = 1;
}
static int cur_lx = -1000, cur_ly;      /* donde se dibujo por ultima vez */
void ui_draw_cursor_at(int x, int y) {
    cur_lx = x; cur_ly = y;
    if (!cur_ok) cursor_build();
    int x0, y0, x1, y1;
    gfx_get_clip(&x0, &y0, &x1, &y1);
    for (int j = 0; j < CUR_H; j++) {
        int yy = y - CUR_OY + j;
        if (yy < y0 || yy >= y1) continue;
        u32 *row = canvas + yy * SCR_W;
        for (int i = 0; i < CUR_W; i++) {
            int xx = x - CUR_OX + i, a = cur_a[j * CUR_W + i];
            if (!a || xx < x0 || xx >= x1) continue;
            u32 f = cur_f[j * CUR_W + i];
            if (a >= 255) { row[xx] = f; continue; }
            u32 d = row[xx]; unsigned ia = 255 - a;
            u32 r = ((f >> 16) & 255) + (((d >> 16) & 255) * ia + 127) / 255;
            u32 g = ((f >> 8) & 255) + (((d >> 8) & 255) * ia + 127) / 255;
            u32 bb = (f & 255) + ((d & 255) * ia + 127) / 255;
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (bb > 255) bb = 255;
            row[xx] = (r << 16) | (g << 8) | bb;
        }
    }
}
/* v1.8.3: saca la flecha de una captura de la pantalla (menu HOME): cada fila se rellena de un costado al otro */
void ui_cursor_erase(u32 *px) {
    int x0 = cur_lx - CUR_OX - 1, x1 = x0 + CUR_W + 2;
    if (x0 < 0) x0 = 0;
    if (x1 > SCR_W - 1) x1 = SCR_W - 1;
    if (x1 <= x0) return;
    for (int y = cur_ly - CUR_OY; y < cur_ly - CUR_OY + CUR_H; y++) {
        if (y < 0 || y >= SCR_H) continue;
        u32 *r = px + y * SCR_W, a = r[x0], b = r[x1];
        for (int x = x0 + 1; x < x1; x++) r[x] = gfx_mix(a, b, (x - x0) * 255 / (x1 - x0));
    }
}
void ui_draw_cursor(void) {
    if (!in_ptr.valid) return;
    ui_draw_cursor_at(in_ptr.x, in_ptr.y);
}

void ui_present(void) {
    gfx_noclip();
    wii_fx_draw_transition();
    ui_draw_cursor();
    gfx_present();
}

void ui_backdrop(int dim) {
    if (backdrop_fn && !backdrop_suspended) {
        u32 save = UI.down; int sc = UI.consumed;
        UI.down = 0; UI.consumed = 1;     /* el fondo no recibe clics */
        backdrop_fn();
        UI.down = save; UI.consumed = sc;
    } else gfx_clear(C_BG);
    gfx_noclip();
    if (dim) gfx_rect_a(0, 0, SCR_W, SCR_H, 0x000000, dim);
}

void ui_panel(int x, int y, int w, int h, const char *title) {
    gfx_rrect(x + 4, y + 6, w, h, 14, 0x000000, 120);
    gfx_rrect(x, y, w, h, 14, C_PANEL, 255);
    gfx_rframe(x, y, w, h, 14, 1, C_LINE, 255);
    if (title) {
        gfx_rrect(x, y, w, 44, 14, C_BG2, 255);
        gfx_rect(x, y + 30, w, 14, C_BG2);
        gfx_rect(x, y + 44, w, 2, C_ACCENT);
        ui_logo(x + 12, y + 9, 26);
        gfx_text_fit(&font_bold, x + 48, y + 13, title, C_TEXT, w - 64);
    }
}

void ui_spinner(int cx, int cy, int r) {
    int i;
    static const signed char ox[8] = { 0, 7, 10, 7, 0, -7, -10, -7 };
    static const signed char oy[8] = { -10, -7, 0, 7, 10, 7, 0, -7 };
    int head = (anim / 4) % 8;
    for (i = 0; i < 8; i++) {
        int age = (head - i + 8) % 8;
        gfx_circle(cx + ox[i] * r / 10, cy + oy[i] * r / 10, r / 5 + 1, gfx_mix(C_ACCENT, C_PANEL, age * 30), 255);
    }
}

static char toast_msg[200];
static u64 toast_t = 0;
void ui_toast(const char *msg) { utf8_copy(toast_msg, sizeof(toast_msg), msg); toast_t = gettime(); }
static char notice_msg[200];
void ui_notice(const char *msg) { if (msg && msg[0]) utf8_copy(notice_msg, sizeof(notice_msg), msg); else notice_msg[0] = 0; }

int ui_toast_visible(void) {
    if (!toast_msg[0] || !toast_t) return 0;
    return ticks_to_millisecs(gettime() - toast_t) <= 4300;
}
unsigned ui_toast_sig(void) {
    u32 ms = toast_msg[0] && toast_t ? ticks_to_millisecs(gettime() - toast_t) : 99999;
    unsigned h = 2166136261u; const char *m = NULL; int a = 0;
    if (ms <= 4300) { m = toast_msg; a = ms > 4000 && !notice_msg[0] ? 1 + (int)((4300 - ms) / 100) : 255; }
    else if (notice_msg[0]) { m = notice_msg; a = 255; }
    if (!m) return 0;
    for (; *m; m++) h = (h ^ (unsigned char)*m) * 16777619u;
    return (h ^ (unsigned)a) * 16777619u | 1u;
}
static void draw_pill(const char *toast_msg, int a, int ybottom);
void ui_draw_toast(int ybottom) {
    u32 ms = toast_msg[0] && toast_t ? ticks_to_millisecs(gettime() - toast_t) : 99999;
    if (ms <= 4300) draw_pill(toast_msg, ms > 4000 && !notice_msg[0] ? (4300 - ms) * 255 / 300 : 255, ybottom);
    else if (notice_msg[0]) draw_pill(notice_msg, 255, ybottom);   /* aviso fijo (p. ej. sin red) */
}
static void draw_pill(const char *toast_msg, int a, int ybottom) {
    int maxw = SCR_W - 48; if (maxw > 560) maxw = 560;
    int textw = maxw - 34;
    char **ln = NULL; int nall = ui_wrap(&font_body, toast_msg, textw, &ln), i, tw = 0;
    if (nall < 1) { free(ln); return; }
    /* la barra inferior tiene 52 px: 3 lineas no entran; "..." si se corta */
    int n = nall > 2 ? 2 : nall, cut = nall > n;
    char last[240];
    last[0] = 0;
    if (n > 0) {
        snprintf(last, sizeof(last), "%s", ln[n - 1]);
        if (cut) {
            size_t L = strlen(last);
            if (L + 4 < sizeof(last)) { memcpy(last + L, "\xe2\x80\xa6", 4); last[L + 3] = 0; }
            while (last[0] && gfx_text_w(&font_body, last) > textw) {
                /* recortar un caracter UTF-8 antes de los puntos */
                char *p = last; size_t nch = 0, lasti = 0;
                while (*p && strcmp(p, "\xe2\x80\xa6")) {
                    lasti = (size_t)(p - last);
                    if ((unsigned char)*p < 0x80) p++;
                    else if ((*p & 0xE0) == 0xC0 && p[1]) p += 2;
                    else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) p += 3;
                    else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) p += 4;
                    else p++;
                    nch++;
                }
                if (nch <= 1) { snprintf(last, sizeof(last), "\xe2\x80\xa6"); break; }
                last[lasti] = 0;
                memcpy(last + lasti, "\xe2\x80\xa6", 4);
                last[lasti + 3] = 0;
            }
        }
    }
    for (i = 0; i < n; i++) {
        const char *s = (i == n - 1 && last[0]) ? last : ln[i];
        int cw = gfx_text_w(&font_body, s); if (cw > tw) tw = cw;
    }
    int w = tw + 32; if (w > maxw) w = maxw;
    int lh = font_body.line_h; if (lh < 16) lh = 16;
    int h = 12 + n * lh;
    int bar = 52; /* OSD_BOT = SCR_H-52; no salir de la barra si se dibuja ahi */
    if (ybottom >= SCR_H - 4 && h > bar) h = bar;
    int x = (SCR_W - w) / 2, y = ybottom - h;
    if (y < 4) y = 4;
    gfx_rrect(x, y, w, h, 12, 0x2C2C36, a * 235 / 255);
    gfx_rect_a(x + 10, y + (h - 14) / 2, 3, 14, C_ACCENT, a);
    for (i = 0; i < n; i++) {
        const char *s = (i == n - 1 && last[0]) ? last : ln[i];
        gfx_text(&font_body, x + 22, y + 6 + i * lh, s, gfx_mix(0x2C2C36, C_TEXT, a));
    }
    for (i = 0; i < nall; i++) free(ln[i]);
    free(ln);
}

/* ---------------- espera ---------------- */
static void busy_draw(void) {
    ui_backdrop(150);
    int w = 420, h = 150, x = (SCR_W - w) / 2, y = (SCR_H - h) / 2;
    ui_panel(x, y, w, h, busy_title);
    ui_spinner(x + 44, y + 92, 16);
    gfx_text_fit(&font_body, x + 78, y + 72, busy_msg, C_TEXT, w - 96);
    gfx_text(&font_small, x + 78, y + 100, home_txt_cancel_hint(), C_FAINT);
    ui_present();
    busy_last = gettime();
}

void sui_busy(const char *title, const char *msg) {
    utf8_copy(busy_title, sizeof(busy_title), title);
    utf8_copy(busy_msg, sizeof(busy_msg), msg);
    busy_on = 1;
    busy_draw();
    thumbs_pause(1);
}
void sui_busy_end(void) { busy_on = 0; thumbs_pause(0); }

void ui_busy_tick(void) {
    if (LWP_GetSelf() != ui_owner) return;
    guard_beat();
    if (!busy_on) return;
    if (ticks_to_millisecs(gettime() - busy_last) < 66) return;
    anim += 3;
    busy_draw();
}

static void wait_release(void) {
    int i;
    for (i = 0; i < 2; i++) { if (in_poll() & WPAD_BUTTON_HOME) ui_quit = 1; VIDEO_WaitVSync(); }
}

/* ---------------- teclado en pantalla ---------------- */
#define KB_ROWS 4
enum { K_SPACE, K_BACK, K_CLEAR, K_SHIFT, K_ACCENT, K_CANCEL, K_OK, K_EMOTE, K_NSPECIAL };
/* Per-language letter rows (10 chars, Latin-1). Only Spanish keeps ñ on the main layout.
 * FR/DE/IT/NL/PT (and áéíóú in ES) use a dead key (áé) for accents; - and _ stay for slugs. */
static const char *kb_rows_for(int row) {
    static const char *en[KB_ROWS] = { "1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm-_." };
    static const char *es[KB_ROWS] = { "1234567890", "qwertyuiop", "asdfghjkl\xf1", "zxcvbnm-_." };
    return (ui_lang == LANG_ES ? es : en)[row];
}
static int kb_has_accent(void) {
    return ui_lang==LANG_ES || ui_lang==LANG_FR || ui_lang==LANG_DE
        || ui_lang==LANG_IT || ui_lang==LANG_NL || ui_lang==LANG_PT;
}
static int kb_upper(int ch) {
    if (ch >= 'a' && ch <= 'z') return ch - 32;
    if (ch == 0xDF) return 0xDF;                 /* ß */
    if (ch >= 0xE0 && ch <= 0xFE && ch != 0xF7) return ch - 0x20;
    return ch;
}
static int kb_accent_apply(int ch, int shift) {
    int l = ui_lang, base = ch;
    if (base >= 'A' && base <= 'Z') base += 32;
    #define P(lo, pri, sec) if (base==(lo)) return (shift?(sec):(pri))
    if (l==LANG_ES) { P('a',0xE1,0xC1); P('e',0xE9,0xC9); P('i',0xED,0xCD); P('o',0xF3,0xD3); P('u',0xFA,0xFC); P('n',0xF1,0xD1); P('y',0xFD,0xDD); }
    if (l==LANG_FR) { P('a',0xE0,0xE2); P('e',0xE9,0xE8); P('i',0xEE,0xEF); P('o',0xF4,0xF6); P('u',0xF9,0xFB); P('c',0xE7,0xC7); P('y',0xFF,0xFF); }
    if (l==LANG_DE) { P('a',0xE4,0xC4); P('o',0xF6,0xD6); P('u',0xFC,0xDC); P('s',0xDF,0xDF); }
    if (l==LANG_IT) { P('a',0xE0,0xE1); P('e',0xE8,0xE9); P('i',0xEC,0xED); P('o',0xF2,0xF3); P('u',0xF9,0xFA); }
    if (l==LANG_NL) { P('a',0xE1,0xE4); P('e',0xE9,0xEB); P('i',0xED,0xEF); P('o',0xF3,0xF6); P('u',0xFA,0xFC); }
    if (l==LANG_PT) { P('a',0xE1,0xE3); P('e',0xE9,0xEA); P('i',0xED,0xEC); P('o',0xF3,0xF4); P('u',0xFA,0xF9); P('c',0xE7,0xC7); P('n',0xF5,0xF5); }
    #undef P
    return 0;   /* no mapping: leave the pending accent and do not consume the key */
}

static void kb_char(char *buf, int max, int *len, int ch) {
    /* inserta Latin-1 como UTF-8 */
    if (ch < 0x80) { if (*len < max) { buf[(*len)++] = ch; buf[*len] = 0; } }
    else if (*len + 1 < max) { buf[(*len)++] = 0xC0 | (ch >> 6); buf[(*len)++] = 0x80 | (ch & 0x3F); buf[*len] = 0; }
}
/* selector de emotes en el teclado. La app los fija antes de abrir el teclado
 * (redaccion del chat) y los limpia despues; en las demas pantallas quedan en NULL. */
int (*sui_kb_emote_hook)(char *out, int cap) = NULL;              /* abre la grilla; 1 = out tiene el texto a insertar */
int (*sui_kb_preview)(const char *buf, int x, int y, int w) = NULL; /* dibuja el campo con imagenes; devuelve x del cursor o -1 */
static void kb_back(char *buf, int *len) { emote_text_backspace(buf, len); }   /* borra un [emote:ID:nombre] entero o un caracter */

/* ---- teclado en pantalla: capa estatica cacheada + redibujo de rectangulos sucios ----
 * Antes cada cuadro volvia a dibujar el fondo completo (draw_home/etc.), la capa oscura, el panel,
 * las 45 teclas y reconvertia los 640x480 px a YUYV con filtro bilineal (~50 ms por cuadro = 20 fps,
 * 15 fps en 16:9). Ahora el fondo + panel + marco del campo + ayuda se dibujan UNA vez al abrir y se
 * guardan en una copia (kb_snap). Despues, por cuadro solo se redibujan las teclas cuyo estado cambio
 * (foco / puntero encima / apretada), el campo de texto al escribir o al parpadear el cursor, y la
 * flecha del puntero; solo esas filas/columnas se reconvierten a YUYV (gfx_ui_*) y se copian al XFB.
 * Si no cambia nada no se dibuja ni se presenta nada. Mismo aspecto, mismas teclas y entradas. */
typedef struct { int x0, y0, x1, y1; } kb_rect_t;
static u32 *kb_snap = NULL;
static void kb_rect_add(kb_rect_t *L, int *n, int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > SCR_W) x1 = SCR_W;
    if (y1 > SCR_H) y1 = SCR_H;
    if (x1 <= x0 || y1 <= y0) return;
    if (*n >= 16) {   /* demasiados: una sola union */
        for (int i = 1; i < *n; i++) { if (L[i].x0 < L[0].x0) L[0].x0 = L[i].x0; if (L[i].y0 < L[0].y0) L[0].y0 = L[i].y0; if (L[i].x1 > L[0].x1) L[0].x1 = L[i].x1; if (L[i].y1 > L[0].y1) L[0].y1 = L[i].y1; }
        *n = 1;
    }
    L[*n].x0 = x0; L[*n].y0 = y0; L[*n].x1 = x1; L[*n].y1 = y1; (*n)++;
}
static int kb_isect(const kb_rect_t *a, int x0, int y0, int x1, int y1) { return a->x0 < x1 && x0 < a->x1 && a->y0 < y1 && y0 < a->y1; }
static void kb_rects_merge(kb_rect_t *L, int *n) {
    int again = 1;
    while (again) {
        again = 0;
        for (int i = 0; i < *n && !again; i++) for (int j = i + 1; j < *n; j++) {
            if (kb_isect(&L[i], L[j].x0, L[j].y0, L[j].x1, L[j].y1)) {
                if (L[j].x0 < L[i].x0) L[i].x0 = L[j].x0;
                if (L[j].y0 < L[i].y0) L[i].y0 = L[j].y0;
                if (L[j].x1 > L[i].x1) L[i].x1 = L[j].x1;
                if (L[j].y1 > L[i].y1) L[i].y1 = L[j].y1;
                L[j] = L[--(*n)];
                again = 1; break;
            }
        }
    }
}
static void kb_restore(const kb_rect_t *R) {
    for (int y = R->y0; y < R->y1; y++) memcpy(canvas + y * SCR_W + R->x0, kb_snap + y * SCR_W + R->x0, (R->x1 - R->x0) * sizeof(u32));
}
#define KB_CURSOR_RECT(L, n, x, y) kb_rect_add(L, n, (x) - 1, (y) - 1, (x) + 22, (y) + 30)

#ifdef KBD_BENCH
#include <stdarg.h>
extern unsigned gfx_last_conv_us;
static FILE *kbf = NULL;
static void kbl(const char *fmt, ...) {
    if (!kbf) kbf = fopen("sd:/kbd-bench.log", "w");
    if (!kbf) return;
    va_list ap; va_start(ap, fmt); vfprintf(kbf, fmt, ap); va_end(ap); fputc('\n', kbf); fflush(kbf);
}
#define KBT() ((unsigned)ticks_to_microsecs(gettime()))
#endif

/* ---- interfaz nueva: teclado alfabetico acoplado a la izquierda (pantalla Buscar) ----
 * Mismas teclas y mismos botones (A tecla, B borrar, + buscar, - cancelar, cruceta, teclado USB);
 * solo cambia la disposicion: 6 columnas a-z/0-9 y las teclas especiales en dos filas. */
int sui_kb_side = 0;
int sui_kb_side_exit = 0;
#define KB_SIDE_ROWS 7
static const char *kb_row_any(int side, int row) {
    static const char *sd_en[KB_SIDE_ROWS] = { "abcdef", "ghijkl", "mnopqr", "stuvwx", "yz1234", "567890", "-_.'@#" };
    static const char *sd_es[KB_SIDE_ROWS] = { "abcdef", "ghijkl", "mnopqr", "stuvwx", "yz1234", "567890", "\xf1-_.'@" };
    if (side) return (ui_lang == LANG_ES ? sd_es : sd_en)[row];
    return kb_rows_for(row);
}
static int kb_side_ok_icon = 0;   /* 1: la tecla Buscar del teclado lateral va solo con icono */
static void kb_side_geom(int *px, int *py, int *pw, int *ph, int *fx, int *fy, int *fw, int *fh, int *kw, int *kh, int *gap, int *kx0, int *ky0, int *spx, int *swd, int *spy) {
    *px = 16; *py = 60; *pw = gfx_widescreen() ? 300 : 250; *ph = SCR_H - 28 - *py;
    *fx = *px; *fy = *py; *fw = *pw; *fh = 38;
    *gap = 6; *kw = (*pw - 5 * *gap) / 6; *kh = 29; *kx0 = *px; *ky0 = *fy + *fh + 10;
    int y1 = *ky0 + KB_SIDE_ROWS * (*kh + *gap) + 2, y2 = y1 + *kh + *gap, k;
    int w3 = (*pw - 2 * *gap) / 3;
    for (k = 0; k < K_NSPECIAL; k++) { spx[k] = *px; swd[k] = 0; spy[k] = y2; }
    spx[K_SPACE] = *px; spx[K_BACK] = *px + w3 + *gap; spx[K_CLEAR] = *px + 2 * (w3 + *gap);
    swd[K_SPACE] = swd[K_BACK] = swd[K_CLEAR] = w3; spy[K_SPACE] = spy[K_BACK] = spy[K_CLEAR] = y1;
    int order[4], n = 0; order[n++] = K_SHIFT; if (kb_has_accent()) order[n++] = K_ACCENT; order[n++] = K_CANCEL; order[n++] = K_OK;
    /* r6: anchos segun la etiqueta traducida (antes 4 iguales de ~70 px: "Such\xe2\x80\xa6"/"Cher\xe2\x80\xa6" en de/fr).
     * Primero con font_bold; si no entra, con font_small (ui_button cambia solo de fuente); si tampoco,
     * Buscar queda solo con el icono. El sobrante se reparte parejo. */
    const char *lab[K_NSPECIAL] = { 0 };
    lab[K_SHIFT] = T("Mayus"); lab[K_ACCENT] = "\xc3\xa1\xc3\xa9"; lab[K_CANCEL] = T("Cancelar"); lab[K_OK] = T("Buscar");
    int icon = *kh * 9 / 20 + 8, want[4], sum = 0, pass;
    kb_side_ok_icon = 0;
    for (pass = 0; pass < 3; pass++) {
        const Font *f = pass == 0 ? &font_bold : &font_small;
        sum = (n - 1) * *gap;
        for (k = 0; k < n; k++) {
            int q = order[k], tw = (q == K_OK && pass == 2) ? 0 : gfx_text_w(f, lab[q]);
            want[k] = tw + 12 + (q == K_OK ? icon - (tw ? 0 : 8) : 0);
            if (want[k] < 34) want[k] = 34;
            sum += want[k];
        }
        if (sum <= *pw) break;
    }
    if (pass >= 3) pass = 2;
    kb_side_ok_icon = pass == 2;
    int extra = *pw - sum, x = *px;
    for (k = 0; k < n; k++) {
        int w = want[k] + (extra > 0 ? extra / n + (k < extra % n ? 1 : 0) : 0);
        if (k == n - 1) w = *px + *pw - x;   /* la ultima llega justo al borde */
        spx[order[k]] = x; swd[order[k]] = w; spy[order[k]] = y2; x += w + *gap;
    }
}
/* teclado acoplado sin foco (pantalla Buscar cuando no se esta escribiendo). Devuelve 1 si se toco. */
int sui_kb_side_preview(const char *buf) {
    int px, py, pw, ph, fx, fy, fw, fh, kw, kh, gap, kx0, ky0, spx[K_NSPECIAL], swd[K_NSPECIAL], spy[K_NSPECIAL], i, k;
    const char *sl[K_NSPECIAL] = { T("Espacio"), T("Borrar"), T("Limpiar"), T("Mayus"), "\xc3\xa1\xc3\xa9", T("Cancelar"), T("Buscar"), T("Emotes") };
    kb_side_geom(&px, &py, &pw, &ph, &fx, &fy, &fw, &fh, &kw, &kh, &gap, &kx0, &ky0, spx, swd, spy);
    (void)ph;
    gfx_rrect(fx, fy, fw, fh, 8, 0x1A1C20, 255);
    gfx_rframe(fx, fy, fw, fh, 8, 1, C_LINE, 255);
    gfx_icon(IC_SEARCH, fx + 22, fy + fh / 2, 16, C_DIM);
    if (buf && buf[0]) gfx_text_fit(&font_title, fx + 42, fy + 6, buf, C_TEXT, fw - 54);
    else gfx_text(&font_body, fx + 44, fy + 11, T("Canal o slug"), C_FAINT);
    u32 sd = UI.down; int sc = UI.consumed; UI.down = 0;
    for (i = 0; i < KB_SIDE_ROWS; i++) for (k = 0; k < 6; k++) {
        unsigned char ch = (unsigned char)kb_row_any(1, i)[k]; char lb[4] = { 0 };
        if (ch < 0x80) lb[0] = ch; else { lb[0] = 0xC0 | (ch >> 6); lb[1] = 0x80 | (ch & 0x3F); }
        ui_button(kx0 + k * (kw + gap), ky0 + i * (kh + gap), kw, kh, lb, 0, BS_GHOST, 0);
    }
    for (k = 0; k < K_EMOTE; k++) {
        if (!swd[k]) continue;
        ui_button(spx[k], spy[k], swd[k], kh, (k == K_OK && kb_side_ok_icon) ? NULL : sl[k], k == K_OK ? IC_SEARCH : (k == K_BACK ? IC_BACK : 0), k == K_OK ? BS_ACCENT : BS_GHOST, 0);
    }
    UI.down = sd; UI.consumed = sc;
    return ui_click(px, py, pw, spy[K_OK] + kh - py);
}
/* barra inferior de ayuda de la interfaz nueva: (glifo, texto) por par, alineada a la derecha.
 * Cada ayuda tambien se puede tocar con el puntero; devuelve su indice o -1. */
int ui_hint_hot = 0, ui_hint_x0 = 0;
int ui_hint_bar(const char *const *it, int n) {
    int y = SCR_H - 26, i, tot = 0, hit = -1;
    ui_hint_hot = 0;
    gfx_rect(0, y, SCR_W, 26, 0x000000);
    for (i = 0; i < n; i++) tot += 22 + gfx_text_w(&font_small, it[2 * i + 1]) + 18;
    int x = SCR_W - 12 - tot;
    if (x < 8) x = 8;
    ui_hint_x0 = x - 4;
    for (i = 0; i < n; i++) {
        int lw = gfx_text_w(&font_small, it[2 * i + 1]), w = 22 + lw;
        int hov = ui_hover(x - 4, y, w + 8, 26);
        if (hov) ui_hint_hot = 1;
        gfx_ring(x + 8, y + 13, 9, 1, hov ? C_ACCENT : C_DIM, 255);
        if (it[2 * i][0] == 1 || it[2 * i][0] == 2) {   /* interfaz nueva: flecha de la cruceta (arriba / abajo) */
            u32 c = hov ? C_ACCENT : C_TEXT; int cx = x + 8, cy = y + 13;
            if (it[2 * i][0] == 1) gfx_tri(cx, cy - 4, cx + 5, cy + 3, cx - 5, cy + 3, c);
            else gfx_tri(cx - 5, cy - 3, cx + 5, cy - 3, cx, cy + 4, c);
        } else
        gfx_text_c(&font_small, x + 8, y + 5, it[2 * i], hov ? C_ACCENT : C_TEXT);
        gfx_text(&font_small, x + 22, y + 5, it[2 * i + 1], hov ? C_TEXT : C_DIM);
        if (ui_click(x - 4, y, w + 8, 26)) hit = i;
        x += w + 18;
    }
    return hit;
}

int sui_text_input_ex(const char *title, const char *hint, char *buf, int max,const char *accept,const char *placeholder) {
    int r = 1, c = 0, shift = 0, accent = 0, len = strlen(buf), done = -1, i, k;
    const int side = sui_kb_side;
    const int KR = side ? KB_SIDE_ROWS : KB_ROWS, KC = side ? 6 : 10, KN = KR * KC;
#define krow(i) kb_row_any(side, (i))
    int px = (SCR_W-592)/2, py = 40, pw = 592, ph = 404;   /* 20 px mas: la ayuda ya no pisa la ultima fila */
    const char *sl[K_NSPECIAL] = { T("Espacio"), T("Borrar"), T("Limpiar"), T("Mayus"), "áé", T("Cancelar"), T("Buscar"), T("Emotes") };
    /* widths: with the accent key, Space shrinks so the row still fits */
    const int NK = KN + K_NSPECIAL;
    /* geometria fija del teclado */
    int fx = px + 20, fy = py + 76, fw = pw - 40, fh = 44;
    int kw = 50, kh = 42, gap = 6, kx0 = px + (pw - (KC * kw + (KC - 1) * gap)) / 2, ky0 = py + 136;
    int spx[K_NSPECIAL] = { 0 }, swd[K_NSPECIAL] = { 0 };
    {
        int has0 = sui_kb_emote_hook != NULL, nsp0 = has0 ? K_NSPECIAL : K_EMOTE, use_acc = kb_has_accent();
        int rowW = KC * kw + (KC - 1) * gap, pad, cnt = 0, sum, kk2;
        /* widths follow the translated labels (+ icon room on Back/Search) so nothing is clipped in any language */
        for (kk2 = 0; kk2 < nsp0; kk2++) if (!(kk2 == K_ACCENT && !use_acc)) cnt++;
        for (pad = 22; ; pad -= 2) {
            sum = gap * (cnt - 1);
            for (kk2 = 0; kk2 < nsp0; kk2++) {
                if (kk2 == K_ACCENT && !use_acc) { swd[kk2] = 0; continue; }
                swd[kk2] = gfx_text_w(&font_bold, sl[kk2]) + pad + ((kk2 == K_BACK || kk2 == K_OK) ? 26 : 0);
                if (swd[kk2] < 44) swd[kk2] = 44;
                sum += swd[kk2];
            }
            if (sum <= rowW || pad <= 6) break;
        }
        if (sum > rowW) { /* last resort: trim Space, then the rest evenly */
            int over = sum - rowW, t = swd[K_SPACE] - 44;
            if (t > over) t = over;
            swd[K_SPACE] -= t; over -= t;
            for (kk2 = 0; over > 0 && kk2 < nsp0 * 4; kk2++) { int q = kk2 % nsp0; if (swd[q] > 40) { swd[q]--; over--; } }
        } else if (sum < rowW && swd[K_SPACE] < 88) {
            int add = rowW - sum; if (swd[K_SPACE] + add > 88) add = 88 - swd[K_SPACE];
            swd[K_SPACE] += add;
        }
        const int *sw = swd;
        int sx = kx0;
        for (k = 0; k < nsp0; k++) {
            if (k == K_ACCENT && !use_acc) { spx[k] = sx; continue; }
            if (k == K_EMOTE) sx = kx0 + KC * kw + (KC - 1) * gap - sw[k];
            spx[k] = sx; sx += sw[k] + gap;
        }
    }
    int sy = ky0 + KR * (kh + gap) + 4;
    int spy[K_NSPECIAL], spy_max = sy;
    for (k = 0; k < K_NSPECIAL; k++) spy[k] = sy;
    if (side) { kb_side_geom(&px, &py, &pw, &ph, &fx, &fy, &fw, &fh, &kw, &kh, &gap, &kx0, &ky0, spx, swd, spy); spy_max = spy[K_OK]; sy = spy[K_SPACE]; r = 0; }
    int need_full = 1, have_snap = 0;
    unsigned th_gen = thumbs_ready_gen(); u64 th_t = 0;   /* interfaz nueva: fondo de Buscar con imagenes que llegan despues */
    if (side) sui_kb_side_exit = 0;
    unsigned char kst[64];
    unsigned kb_hash = 0; int kb_phase = -1, pcx = -1000, pcy = -1000, pcv = 0, pshift = 0, paccent = 0;
    memset(kst, 0xFF, sizeof kst);
#ifdef KBD_BENCH
    unsigned kb_t_open = KBT(), kb_t_prev = kb_t_open, kb_frame = 0, kb_sum_draw[3] = {0}, kb_sum_pres[3] = {0}, kb_sum_conv[3] = {0}, kb_n[3] = {0}, kb_max[3] = {0}, kb_first = 0, kb_present_n[3] = {0}, kb_loop[3] = {0};
    kbl("keyboard open (canvas %d)", SCR_W);
#endif
    if (!kb_snap) kb_snap = KB_MEM2_ALLOC((u32)(SCR_MAX_W * SCR_H * sizeof(u32)), 32);
    in_flush_keys();
    if (in_poll() & WPAD_BUTTON_HOME) ui_quit = 1;   /* descarta el flanco del boton que abrio el teclado (antes: 2 cuadros de espera = ~33 ms) */
    while (SYS_MainLoop() && done < 0 && !ui_quit) {
        u32 d = in_poll();
        int key;
#ifdef KBD_BENCH
        unsigned kb_t0 = KBT();
        if (kb_frame == 90) in_set_ptr(100, 200, 1);
        if (kb_frame > 90 && kb_frame < 100) in_set_ptr(100 + (kb_frame - 90) * 6, 200 + ((kb_frame / 7) % 4) * 48, 1);
        if (kb_frame >= 100 && kb_frame < 140) in_set_ptr(spx[K_SHIFT] + 20, sy + 20, 1);
        if (kb_frame == 104) in_inject_btn(WPAD_BUTTON_A);
        if (kb_frame > 140 && kb_frame < 170) in_set_ptr(100 + (kb_frame - 90) * 6, 200 + ((kb_frame / 7) % 4) * 48, 1);
        if (kb_frame >= 180 && kb_frame < 220 && kb_frame % 8 == 0) in_inject_key("hola mundo"[(kb_frame - 180) / 8 % 10]);
        if (kb_frame == 240) in_inject_key(27);
#endif
        ui_begin(d);
        while ((key = in_key()) != 0) {
            if (key == 13) done = 1;
            else if (key == 27) done = 0;
            else if (key == 8) kb_back(buf, &len);
            else if ((key >= 32 && key < 127) || (key >= 0xA0 && key <= 0xFF)) {
                int kch = key;
                if (accent) { int m = kb_accent_apply(kch, shift); if (m) { kch = m; accent = 0; } }
                kb_char(buf, max, &len, kch);
            }
        }
        if (d & WPAD_BUTTON_HOME) { done = 0; ui_quit = 1; }
        if (side) {   /* las miniaturas/avatares del fondo (Directos destacados) llegan despues: redibujar la capa fija */
            unsigned g = thumbs_ready_gen(); u64 tn = gettime();
            if (g != th_gen && (!th_t || ticks_to_millisecs(tn - th_t) >= 300)) { th_gen = g; th_t = tn; need_full = 1; }
            /* puntero sobre el contenido de la derecha: redibujar el fondo para que se vea el marco de hover */
            static int out_was = 0, ox = -1000, oy = -1000; static u64 out_t = 0;
            int out = in_ptr.valid && (in_ptr.x >= px + pw + 14 || in_ptr.y < py - 8);
            if ((out != out_was || (out && (abs(in_ptr.x - ox) + abs(in_ptr.y - oy) >= 4))) && (!out_t || ticks_to_millisecs(tn - out_t) >= 120)) {
                out_was = out; ox = in_ptr.x; oy = in_ptr.y; out_t = tn; need_full = 1;
            }
        }
        if (d & WPAD_BUTTON_UP)    r = (r + KR) % (KR + 1);
        if (d & WPAD_BUTTON_DOWN)  r = (r + 1) % (KR + 1);
        int has_emo = sui_kb_emote_hook != NULL, nsp = has_emo ? K_NSPECIAL : K_EMOTE;
        const int *sw = swd;
        int cols = (r == KR) ? nsp : KC;
        if (c >= cols) c = cols - 1;
        if (d & WPAD_BUTTON_LEFT)  do { c = (c + cols - 1) % cols; } while (r == KR && c == K_ACCENT && !kb_has_accent());
        if ((d & WPAD_BUTTON_RIGHT) && side && r < KR && c == cols - 1) { sui_kb_side_exit = 2; done = 0; d &= ~WPAD_BUTTON_RIGHT; }   /* interfaz nueva: Derecha desde la ultima columna -> canales / destacados */
        if (d & WPAD_BUTTON_RIGHT) do { c = (c + 1) % cols; } while (r == KR && c == K_ACCENT && !kb_has_accent());
        if (r == KR && c == K_ACCENT && !kb_has_accent()) c = (c + 1) % cols;
        if (d & WPAD_BUTTON_PLUS)  done = 1;
        if (d & WPAD_BUTTON_MINUS) done = 0;
        if (d & WPAD_BUTTON_B)     kb_back(buf, &len);
        int fire = -1;   /* tecla activada por A (puntero o foco) */

        /* ---- logica de teclas: puntero encima -> foco; A sobre una tecla ---- */
        for (i = 0; i < KR; i++) for (k = 0; k < KC; k++) {
            int x = kx0 + k * (kw + gap), y = ky0 + i * (kh + gap);
            if (ui_hover(x, y, kw, kh)) { r = i; c = k; }
            if (ui_click(x, y, kw, kh)) {
                unsigned char ch = (unsigned char)krow(i)[k];
                if (accent) { int m = kb_accent_apply(ch, shift); if (m) { ch = (unsigned char)m; accent = 0; } else if (shift) ch = kb_upper(ch); }
                else if (shift) ch = kb_upper(ch);
                fire = 1000 + ch;
            }
        }
        for (k = 0; k < nsp; k++) {
            if (k == K_ACCENT && !kb_has_accent()) continue;
            if (ui_hover(spx[k], spy[k], sw[k], kh)) { r = KR; c = k; }
            if (ui_click(spx[k], spy[k], sw[k], kh)) fire = k;
        }
        /* si el puntero salio de una tecla, el foco queda donde estaba */

#ifdef KBD_BENCH
        unsigned kb_t1pre = KBT();
#endif
        /* ---- dibujo ---- */
        int did_present = 0;
        {
            kb_rect_t L[18]; int nl = 0;
            int phase = (int)((ticks_to_millisecs(gettime()) / 500) & 1);
            unsigned h = 2166136261u; for (const unsigned char *q = (const unsigned char *)buf; *q; q++) h = (h ^ *q) * 16777619u;
            int text_chg = h != kb_hash || phase != kb_phase;
            int ptr_chg = in_ptr.valid != pcv || (in_ptr.valid && (in_ptr.x != pcx || in_ptr.y != pcy));
            if (need_full) {
                /* capa estatica: fondo + capa oscura + panel + titulo + ayuda + marco del campo */
#ifdef KBD_BENCH
                unsigned kq0 = KBT();
#endif
                if (side) {
                    ui_backdrop(0);
                    gfx_rect(0, py - 8, px + pw + 14, SCR_H - 26 - (py - 8), C_BG);
                    gfx_rrect(fx, fy, fw, fh, 8, 0x1A1C20, 255);
                    gfx_rframe(fx, fy, fw, fh, 8, 2, C_ACCENT, 255);
                    gfx_icon(IC_SEARCH, fx + 22, fy + fh / 2, 16, C_DIM);
                    { const char *hb[] = { "A", T("Escribir"), "B", T("Borrar"), "+", T("Buscar"), "-", T("Cancelar") }; u32 sd = UI.down; UI.down = 0; ui_hint_bar(hb, 4); UI.down = sd; }
                    gfx_noclip();
                    if (kb_snap) { memcpy(kb_snap, canvas, SCR_W * SCR_H * sizeof(u32)); have_snap = 1; }
                    kb_rect_add(L, &nl, 0, 0, SCR_W, SCR_H);
                    memset(kst, 0xFF, sizeof kst);
                    goto kb_static_done;
                }
                ui_backdrop(170);
#ifdef KBD_BENCH
                unsigned kq1 = KBT();
#endif
                ui_panel(px, py, pw, ph, title);
                if (hint) gfx_text_fit(&font_small, px + 22, py + 56, hint, C_DIM, pw - 44);
                gfx_rrect(fx, fy, fw, fh, 10, 0x0B0B0E, 255);
                gfx_rframe(fx, fy, fw, fh, 10, 2, C_ACCENT, 255);
                gfx_icon(IC_SEARCH, fx + 22, fy + fh / 2, 18, C_DIM);
                gfx_text_c(&font_small, SCR_W / 2, py + ph - 22, has_emo ? T("A: tecla   B: borrar   +: aceptar   -: cancelar   2: emotes") : T("A: tecla   B: borrar   +: buscar   -: cancelar   (también teclado USB)"), C_FAINT);
                gfx_noclip();
#ifdef KBD_BENCH
                unsigned kq2 = KBT();
#endif
                if (kb_snap) { memcpy(kb_snap, canvas, SCR_W * SCR_H * sizeof(u32)); have_snap = 1; }
#ifdef KBD_BENCH
                kbl("full-layer: backdrop+dim %u us, panel+static %u us, snapshot memcpy %u us", kq1 - kq0, kq2 - kq1, KBT() - kq2);
#endif
                kb_rect_add(L, &nl, 0, 0, SCR_W, SCR_H);
                memset(kst, 0xFF, sizeof kst);
                kb_static_done: ;
            } else if (have_snap) {
                if (ptr_chg) { if (pcv) KB_CURSOR_RECT(L, &nl, pcx, pcy); if (in_ptr.valid) KB_CURSOR_RECT(L, &nl, in_ptr.x, in_ptr.y); }
                if (text_chg) kb_rect_add(L, &nl, fx, fy, fx + fw, fy + fh);
                if (shift != pshift || accent != paccent) kb_rect_add(L, &nl, kx0 - 3, ky0 - 3, kx0 + KC * kw + (KC - 1) * gap + 3, spy_max + kh + 4);
            }
            /* estado de cada tecla: bit0 foco, bit1 puntero encima, bit2 apretada */
            if (have_snap || !kb_snap) for (i = 0; i < NK; i++) {
                int x, y, w;
                if (i < KN) { x = kx0 + (i % KC) * (kw + gap); y = ky0 + (i / KC) * (kh + gap); w = kw; }
                else { int kk = i - KN; if (kk >= nsp || (kk == K_ACCENT && !kb_has_accent())) { kst[i] = 0; continue; } x = spx[kk]; y = spy[kk]; w = sw[kk]; }
                int foc = i < KN ? (r == i / KC && c == i % KC) : (r == KR && c == i - KN);
                int hov = ui_hover(x, y, w, kh);
                unsigned char st = (foc ? 1 : 0) | (hov ? 2 : 0) | (hov && (in_ptr.held & WPAD_BUTTON_A) ? 4 : 0);
                if (st != kst[i]) { kst[i] = st; if (!need_full && shift == pshift) kb_rect_add(L, &nl, x - 3, y - 3, x + w + 3, y + kh + 4); }
            }
            if (nl && !need_full && !ptr_chg && in_ptr.valid) KB_CURSOR_RECT(L, &nl, in_ptr.x, in_ptr.y);   /* la flecha se redibuja sobre un rectangulo restaurado */
            if (nl) {
                kb_rects_merge(L, &nl);
                /* si algun rectangulo toca el campo, se repinta el campo completo (emote_preview_draw fija su propio recorte) */
                { int grew = 0; for (int q = 0; q < nl; q++) if (kb_isect(&L[q], fx, fy, fx + fw, fy + fh)) { if (fx < L[q].x0) L[q].x0 = fx; if (fy < L[q].y0) L[q].y0 = fy; if (fx + fw > L[q].x1) L[q].x1 = fx + fw; if (fy + fh > L[q].y1) L[q].y1 = fy + fh; grew = 1; } if (grew) kb_rects_merge(L, &nl); }
                for (int q = 0; q < nl; q++) {
                    const kb_rect_t *R = &L[q];
                    if (have_snap && !need_full) kb_restore(R);
                    gfx_clip(R->x0, R->y0, R->x1 - R->x0, R->y1 - R->y0);
                    /* contenido del campo */
                    if (kb_isect(R, fx, fy, fx + fw, fy + fh)) {
                        int cx = buf[0] && sui_kb_preview ? sui_kb_preview(buf, fx + 42, fy + 12, fw - 70) : -1;
                        if (cx < 0) {
                            const char *show = buf;
                            while (gfx_text_w(&font_title, show) > fw - 70 && *show) { const char *qq = show; utf8_next(&qq); show = qq; }
                            cx = fx + 44 + gfx_text(&font_title, fx + 42, fy + 9, show, C_TEXT);
                        }
                        gfx_clip(R->x0, R->y0, R->x1 - R->x0, R->y1 - R->y0);   /* la vista previa de emotes cambia el recorte */
                        if (!buf[0]) gfx_text(&font_body, fx + 44, fy + 14, placeholder, C_FAINT);
                        if (phase) gfx_rect(cx, fy + 10, 2, 25, C_ACCENT);
                    }
                    /* teclas que tocan el rectangulo */
                    for (i = 0; i < NK; i++) {
                        int x, y, w; const char *lab; char lb[4] = { 0 }; int ic = 0, st = BS_NORMAL, foc;
                        if (i < KN) {
                            int ri = i / KC, ci = i % KC;
                            x = kx0 + ci * (kw + gap); y = ky0 + ri * (kh + gap); w = kw;
                            if (!kb_isect(R, x - 3, y - 3, x + w + 3, y + kh + 4)) continue;
                            unsigned char ch = krow(ri)[ci];
                            if (shift) ch = kb_upper(ch);
                            if (ch < 0x80) lb[0] = ch; else { lb[0] = 0xC0 | (ch >> 6); lb[1] = 0x80 | (ch & 0x3F); }
                            lab = lb; foc = (r == ri && c == ci);
                        } else {
                            int kk = i - KN;
                            if (kk >= nsp) continue;
                            if (kk == K_ACCENT && !kb_has_accent()) continue;
                            x = spx[kk]; y = spy[kk]; w = sw[kk];
                            if (!kb_isect(R, x - 3, y - 3, x + w + 3, y + kh + 4)) continue;
                            st = kk == K_OK ? BS_ACCENT : ((kk == K_SHIFT && shift) || (kk == K_ACCENT && accent) ? BS_ACCENT : BS_NORMAL);
                            ic = kk == K_OK ? IC_SEARCH : (kk == K_BACK ? IC_BACK : 0);
                            lab = kk == K_OK ? ((side && kb_side_ok_icon) ? NULL : accept) : sl[kk]; foc = (r == KR && c == kk);
                        }
                        { u32 sd = UI.down; UI.down = 0; ui_button(x, y, w, kh, lab, ic, st, foc); UI.down = sd; }
                    }
                }
                gfx_noclip();
                if (in_ptr.valid) ui_draw_cursor();
                if (need_full) gfx_ui_cache_rows(0, SCR_H);
                else { for (int q = 0; q < nl; q++) gfx_ui_mark_rect(L[q].x0, L[q].y0, L[q].x1, L[q].y1); gfx_ui_commit_rows(); }
#ifdef KBD_BENCH
                unsigned kb_t1 = KBT();
#endif
                gfx_composite(NULL, 0, 0, 0, 0, NULL);
                did_present = 1;
#ifdef KBD_BENCH
                { unsigned kb_t2 = KBT(); int ph2 = kb_frame < 90 ? 0 : (kb_frame < 180 ? 1 : 2);
                  if (!kb_first) { kb_first = kb_t2 - kb_t_open; kbl("first frame presented %u us after open (draw %u us, present %u us, convert %u us)", kb_first, kb_t1 - kb_t0, kb_t2 - kb_t1, gfx_last_conv_us); }
                  kb_sum_draw[ph2] += kb_t1 - kb_t0; kb_sum_pres[ph2] += kb_t2 - kb_t1; kb_sum_conv[ph2] += gfx_last_conv_us; kb_present_n[ph2]++;
                  if (kb_frame < 12 || kb_frame % 30 == 0) kbl("frame %u: draw %u us, present %u us (convert %u us)", kb_frame, kb_t1 - kb_t0, kb_t2 - kb_t1, gfx_last_conv_us); }
#endif
            } else {
                gfx_noclip();
                VIDEO_WaitVSync();   /* sin cambios: no se dibuja ni se presenta nada */
            }
            kb_hash = h; kb_phase = phase; pcv = in_ptr.valid; pcx = in_ptr.x; pcy = in_ptr.y; pshift = shift; paccent = accent;
            need_full = !have_snap;   /* sin copia (MEM2 llena): se redibuja todo como antes */
        }
#ifdef KBD_BENCH
        {
            unsigned kb_t2 = KBT(); int ph = kb_frame < 90 ? 0 : (kb_frame < 180 ? 1 : 2);
            (void)kb_t1pre; (void)did_present;
            kb_n[ph]++; kb_loop[ph] += kb_t2 - kb_t_prev;
            if (kb_t2 - kb_t_prev > kb_max[ph]) kb_max[ph] = kb_t2 - kb_t_prev;
            kb_t_prev = kb_t2; kb_frame++;
            if (kb_frame == 241) {
                static const char *nm[3] = { "idle", "pointer-hover", "typing" };
                for (int q = 0; q < 3; q++) if (kb_n[q]) {
                    unsigned pn = kb_present_n[q] ? kb_present_n[q] : 1;
                    kbl("SUMMARY %-13s loops=%u presented=%u | per presented frame: draw=%u us present=%u us (convert %u us) cpu-work=%u us | avg loop=%u us max=%u us", nm[q], kb_n[q], kb_present_n[q], kb_sum_draw[q] / pn, kb_sum_pres[q] / pn, kb_sum_conv[q] / pn, (kb_sum_draw[q] + kb_sum_conv[q]) / pn, kb_loop[q] / kb_n[q], kb_max[q]);
                }
                kbl("DONE");
            }
        }
#endif

        /* interfaz nueva: A con el puntero fuera del teclado (canales, destacados, pestañas) cierra el teclado
           y el clic pasa a la pantalla Buscar; antes escribia la tecla enfocada */
        if (side && fire < 0 && (d & WPAD_BUTTON_A) && !UI.consumed && in_ptr.valid && (in_ptr.x >= px + pw + 14 || in_ptr.y < py - 8)) {
            sui_kb_side_exit = 1; done = 0; d &= ~WPAD_BUTTON_A;
        }
        if (fire < 0 && (d & WPAD_BUTTON_A) && !UI.consumed)
            fire = r < KR ? -2 : c;
        if (fire == -2) {
            unsigned char ch = (unsigned char)krow(r)[c];
            if (accent) {
                int m = kb_accent_apply(ch, shift);
                if (m) { ch = (unsigned char)m; accent = 0; }
                else if (shift) ch = kb_upper(ch);
            } else if (shift) ch = kb_upper(ch);
            fire = 1000 + ch;
        }
        if (fire >= 1000) kb_char(buf, max, &len, fire - 1000);
        else switch (fire) {
            case K_SPACE:  kb_char(buf, max, &len, ' '); break;
            case K_ACCENT: if (kb_has_accent()) accent = !accent; break;
            case K_BACK:   kb_back(buf, &len); break;
            case K_CLEAR:  len = 0; buf[0] = 0; break;
            case K_SHIFT:  shift = !shift; break;
            case K_CANCEL: done = 0; break;
            case K_OK:     done = 1; break;
            case K_EMOTE:  fire = -3; break;
        }
        if (has_emo && (d & WPAD_BUTTON_2)) fire = -3;
        if (fire == -3) {   /* grilla de emotes; inserta separado por espacios */
            char ins[96] = "";
            if (sui_kb_emote_hook(ins, sizeof ins) && ins[0]) {
                /* el token entra completo o no entra: nunca queda un [emote:ID:nombre] cortado */
                if (!emote_text_insert(buf, max, &len, ins)) ui_toast(T("No entra: el mensaje ya está lleno."));
            }
            wait_release();
            need_full = 1;   /* la grilla de emotes pisó el lienzo: capa estatica de nuevo */
        }
    }
    gfx_ui_cache_invalidate();
#undef krow
    return done == 1;
}

int sui_text_input(const char *title,const char *hint,char *buf,int max){return sui_text_input_ex(title,hint,buf,max,T("Buscar"),T("Canal o slug"));}

/* ---------------- lista (menu) ---------------- */
u32 sui_list(const char *title, const char *help, char **items, int n, int *sel) {
    int top = 0, i, rows = 8, rh = 38;
    int pw = 520, py = 36, ph = 60 + rows * rh + 34;
    int px = (SCR_W-pw)/2;
    wait_release();
    while (SYS_MainLoop() && !ui_quit) {
        u32 d = in_poll();
        ui_begin(d);
        if (d & WPAD_BUTTON_HOME) { ui_quit = 1; return WPAD_BUTTON_HOME; }
        if (d & WPAD_BUTTON_UP)   { *sel = (*sel + n - 1) % n; }
        if (d & WPAD_BUTTON_DOWN) { *sel = (*sel + 1) % n; }
        if (*sel < top) top = *sel;
        if (*sel >= top + rows) top = *sel - rows + 1;
        int clicked = 0;
        ui_backdrop(160);
        ui_panel(px, py, pw, ph, title);
        for (i = 0; i < rows && top + i < n; i++) {
            int k = top + i, y = py + 54 + i * rh;
            char t[120], *nl;
            snprintf(t, sizeof(t), "%s", items[k]);
            nl = strchr(t, '\n');
            if (nl) *nl = 0;
            if (ui_hover(px + 10, y, pw - 20, rh - 4)) *sel = k;
            if (k == *sel) {
                gfx_rrect(px + 10, y, pw - 20, rh - 4, 8, C_PANEL2, 255);
                gfx_rrect(px + 10, y + 6, 4, rh - 16, 2, C_ACCENT, 255);
            }
            gfx_text_fit(&font_bold, px + 26, y + 3, t, k == *sel ? C_TEXT : C_DIM, pw - 50);
            if (nl && nl[1]) gfx_text_fit(&font_small, px + 26, y + 20, nl + 1, C_FAINT, pw - 50);
            if (ui_click(px + 10, y, pw - 20, rh - 4)) { *sel = k; clicked = 1; }
        }
        if (n > rows) {
            int bh = rows * rh, th = bh * rows / n, ty = py + 54 + (bh - th) * top / (n - rows);
            gfx_rrect(px + pw - 8, ty, 4, th, 2, C_LINE, 255);
        }
        int by = py + ph - 32;
        gfx_text(&font_small, px + 20, by + 8, help ? help : T("A: elegir  B: volver"), C_FAINT);
        int back = ui_button(px + pw - 104, by - 2, 88, 28, T("Volver"), IC_BACK, BS_NORMAL, 0);
        ui_present();
        if (clicked) return WPAD_BUTTON_A;
        if (back) return WPAD_BUTTON_B;
        if (UI.consumed) continue;
        if (d & WPAD_BUTTON_A) return WPAD_BUTTON_A;
        if (d & WPAD_BUTTON_B) return WPAD_BUTTON_B;
        if (d & WPAD_BUTTON_PLUS) return WPAD_BUTTON_PLUS;
        if (d & WPAD_BUTTON_MINUS) return WPAD_BUTTON_MINUS;
        if (d & WPAD_BUTTON_1) return WPAD_BUTTON_1;
        if (d & WPAD_BUTTON_2) return WPAD_BUTTON_2;
    }
    ui_quit = 1;
    return WPAD_BUTTON_HOME;
}

/* ---------------- visor de texto ---------------- */
int ui_wrap(const void *fontp, const char *text, int maxw, char ***out) {
    const Font *f=(const Font *)fontp;
    int cap=16,n=0;
    char **v=calloc(cap,sizeof(*v));
    *out=NULL;
    if(!v || maxw<=0) { free(v); return 0; }
    const char *p=text?text:"";
    for(;;) {
        const char *nl=strchr(p,'\n');size_t seg=nl?(size_t)(nl-p):strlen(p);
        char *line=malloc(seg+1);
        if(!line)goto oom;
        memcpy(line,p,seg);line[seg]=0;
        char *s=line;
        do {
            int take=strlen(s);
            while(take>0) {
                char save=s[take];s[take]=0;int w=gfx_text_w(f,s);s[take]=save;
                if(w<=maxw)break;
                int k;
                if(ui_lang==LANG_JA||ui_lang==LANG_ZH||ui_lang==LANG_ZT) {
                    /* CJK: break between characters (never inside a UTF-8 sequence); keep Latin words together when possible */
                    k=take-1;while(k>0&&((unsigned char)s[k]&0xC0)==0x80)k--;
                    if(k>0&&isalnum((unsigned char)s[k-1])&&isalnum((unsigned char)s[k])){int j=k;while(j>0&&s[j]!=' ')j--;if(j>0)k=j;}
                    for(int kn=0;kn<2&&k>1;kn++){   /* no closing punctuation at the start of a line */
                        const unsigned char *q=(const unsigned char *)s+k;
                        int bad=strchr(")]!?,.:;",*q)&&*q||(q[0]==0xE3&&q[1]==0x80&&(q[2]==0x81||q[2]==0x82||q[2]==0x8D||q[2]==0x8F))||(q[0]==0xEF&&q[1]==0xBC&&(q[2]==0x81||q[2]==0x89||q[2]==0x8C||q[2]==0x9A||q[2]==0x9B||q[2]==0x9F));
                        if(!bad)break;
                        k--;while(k>0&&((unsigned char)s[k]&0xC0)==0x80)k--;
                    }
                    take=k>0?k:take-1;
                } else {
                    k=take-1;while(k>0&&s[k]!=' ')k--;
                    if(k>0) take=k;
                    else {
                        /* sin espacio: retroceder un caracter UTF-8, nunca a media secuencia */
                        k=take-1;while(k>0&&((unsigned char)s[k]&0xC0)==0x80)k--;
                        take=k>0?k:take;
                    }
                }
            }
            if(take<=0){
                const char *q=s; utf8_next(&q); take=(int)(q-s);
                if(take<=0) take=*s?1:0;
            }
            if(n>=cap) {
                int nc=cap*2;char **nv=realloc(v,nc*sizeof(*v));
                if(!nv){free(line);goto oom;}v=nv;cap=nc;
            }
            v[n]=malloc(take+1);
            if(!v[n]){free(line);goto oom;}
            memcpy(v[n],s,take);v[n][take]=0;n++;
            s+=take;while(*s==' ')s++;
        }while(*s);
        free(line);if(!nl)break;p=nl+1;
    }
    *out=v;return n;
oom:
    for(int i=0;i<n;i++)free(v[i]);free(v);return 0;
}

u32 sui_text_view(const char *title, const char *help, const char *text) {
    char **lines;
    int px = (SCR_W-540)/2, py = 30, pw = 540, ph = 420, lh = 19, vis = (ph - 100) / lh;
    int n = ui_wrap(&font_body, text ? text : "", pw - 56, &lines), scroll = 0, i;
    u32 ret = WPAD_BUTTON_B;
    wait_release();
    while (SYS_MainLoop() && !ui_quit) {
        int maxs = n > vis ? n - vis : 0;
        u32 d = in_poll();
        ui_begin(d);
        if (d & WPAD_BUTTON_HOME) { ui_quit = 1; ret = WPAD_BUTTON_HOME; break; }
        if (d & WPAD_BUTTON_UP)    { if (scroll > 0) scroll--; }
        if (d & WPAD_BUTTON_DOWN)  { if (scroll < maxs) scroll++; }
        ui_backdrop(160);
        ui_panel(px, py, pw, ph, title);
        gfx_clip(px, py + 54, pw, vis * lh);
        for (i = 0; i < vis && scroll + i < n; i++) gfx_text(&font_body, px + 26, py + 56 + i * lh, lines[scroll + i], C_TEXT);
        gfx_noclip();
        int by = py + ph - 40;
        if (maxs) {
            if (ui_button(px + 20, by, 40, 30, NULL, IC_UP, BS_NORMAL, 0) && scroll > 0) scroll -= vis / 2;
            if (ui_button(px + 66, by, 40, 30, NULL, IC_DOWN, BS_NORMAL, 0)) scroll += vis / 2;
            if (scroll > maxs) scroll = maxs;
            if (scroll < 0) scroll = 0;
        }
        gfx_text(&font_small, px + 120, by + 8, help ? help : T("A/B: volver"), C_FAINT);
        int ok = ui_button(px + pw - 120, by, 100, 30, T("OK"), IC_OK, BS_ACCENT, !in_ptr.valid);
        ui_present();
        if (ok) { ret = WPAD_BUTTON_A; break; }
        if (UI.consumed) continue;
        if (d & WPAD_BUTTON_A)     { ret = WPAD_BUTTON_A; break; }
        if (d & WPAD_BUTTON_B)     { ret = WPAD_BUTTON_B; break; }
        if (d & WPAD_BUTTON_PLUS)  { ret = WPAD_BUTTON_PLUS; break; }
        if (d & WPAD_BUTTON_MINUS) { ret = WPAD_BUTTON_MINUS; break; }
    }
    for (i = 0; i < n; i++) free(lines[i]);
    free(lines);
    return ret;
}

void sui_message(const char *title, const char *text) { sui_text_view(title, T("A/B: continuar"), text); }

int sui_confirm(const char *title, const char *text) {
    char **lines;
    int px = (SCR_W-400)/2, pw = 400, i, n = ui_wrap(&font_body, text, pw - 48, &lines), ph = 120 + n * 19, py = (SCR_H - ph) / 2;
    /* Fail closed: No is default; allocation failure never opts in. */
    if (!lines || !n) return 0;
    int foc = 1, res = -1;
    wait_release();
    while (SYS_MainLoop() && res < 0 && !ui_quit) {
        u32 d = in_poll();
        ui_begin(d);
        if (d & (WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT)) foc ^= 1;
        ui_backdrop(160);
        ui_panel(px, py, pw, ph, title);
        for (i = 0; i < n; i++) gfx_text(&font_body, px + 24, py + 58 + i * 19, lines[i], C_TEXT);
        int by = py + ph - 46;
        if (ui_button(px + pw - 240, by, 100, 32, T("S\xc3\xad"), IC_OK, BS_ACCENT, foc == 0)) res = 1;
        if (ui_button(px + pw - 128, by, 100, 32, T("No"), IC_BACK, BS_NORMAL, foc == 1)) res = 0;
        ui_present();
        if (res >= 0 || UI.consumed) continue;
        if (d & WPAD_BUTTON_A) res = foc == 0;
        if (d & WPAD_BUTTON_B) res = 0;
    }
    for (i = 0; i < n; i++) free(lines[i]);
    free(lines);
    UI.down = 0; UI.consumed = 1; /* no click-through into the parent menu */
    return res == 1;
}
