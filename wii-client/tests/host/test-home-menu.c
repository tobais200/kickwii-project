/* test-home-menu.c - pruebas en PC (ASan/UBSan) del menu HOME v1.8.5 (home_layout.h):
 * posiciones de los botones (4:3 y 16:9), que no se pisen ni se salgan contando el resaltado, zonas del puntero,
 * navegacion con la cruz / Classic / GameCube, eleccion de salida y deteccion del stub del Homebrew Channel.
 * r2: glifos de los textos del Homebrew Channel en los 11 idiomas, memoria top_back (arriba desde HBC) y foco -1. */
#include <stdio.h>
#include <string.h>
#include "home_layout.h"

/* mismos valores que wiiuse/wpad.h */
#define UP 0x0800u
#define DOWN 0x0400u
#define LEFT 0x0100u
#define RIGHT 0x0200u

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int hit(int valid, int px, int py, box_t b) { return valid && px >= b.x && px < b.x + b.w && py >= b.y && py < b.y + b.h; }

/* lo que hace home_menu_open con el puntero en la pantalla principal */
static int pointer_pick(const box_t *b, int valid, int x, int y) {
    int cur = -1;
    if (valid) for (int k = F_CLOSE; k <= F_REMOTE; k++) if (hit(valid, x, y, b[k])) cur = k;
    return cur;
}
static int overlap(box_t a, box_t b, int g) {
    int ax0 = a.x - g, ay0 = a.y - g, ax1 = a.x + a.w + g, ay1 = a.y + a.h + g;
    int bx0 = b.x - g, by0 = b.y - g, bx1 = b.x + b.w + g, by1 = b.y + b.h + g;
    return ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1;
}

static void layout_checks(int W) {
    box_t b[F_N];
    memset(b, 0, sizeof b);
    home_layout(b, W, 480);
    printf("pantalla %d: Menu (%d,%d %dx%d) Reiniciar (%d,%d %dx%d) HBC (%d,%d %dx%d)\n", W,
           b[F_MENU].x, b[F_MENU].y, b[F_MENU].w, b[F_MENU].h, b[F_RESET].x, b[F_RESET].y, b[F_RESET].w, b[F_RESET].h,
           b[F_HBC].x, b[F_HBC].y, b[F_HBC].w, b[F_HBC].h);
    /* los dos botones de siempre: mismo tamano y misma posicion horizontal que en v1.8.4 */
    CHECK(b[F_MENU].x == home_X(175, W) - 139 && b[F_RESET].x == home_X(465, W) - 139, "posiciones horizontales de siempre");
    CHECK(b[F_MENU].w == 278 && b[F_MENU].h == 110 && b[F_RESET].w == 278 && b[F_RESET].h == 110, "tamano de siempre");
    CHECK(b[F_MENU].y == b[F_RESET].y, "misma fila");
    /* dentro de la pantalla, entre la linea de arriba y la de abajo, con el resaltado */
    int main_btn[] = { F_MENU, F_RESET, F_HBC };
    for (int i = 0; i < 3; i++) {
        box_t q = b[main_btn[i]];
        CHECK(q.x - HOME_GLOW >= 0 && q.x + q.w + HOME_GLOW <= W, "boton %d dentro del ancho", main_btn[i]);
        CHECK(q.y - HOME_GLOW > HOME_TOP_Y + 2, "boton %d debajo de la linea de arriba", main_btn[i]);
        CHECK(q.y + q.h + HOME_GLOW < HOME_BOT_Y, "boton %d encima de la linea de abajo", main_btn[i]);
    }
    /* Menu de Wii y Reiniciar quedan como en v1.8.4 (separados 12 px; sus resaltados ya se acercaban asi) */
    CHECK(!overlap(b[F_MENU], b[F_RESET], 0), "Menu de Wii y Reiniciar no se pisan");
    CHECK(b[F_RESET].x - (b[F_MENU].x + b[F_MENU].w) >= 12, "separacion de siempre entre Menu de Wii y Reiniciar");
    CHECK(!overlap(b[F_MENU], b[F_HBC], HOME_GLOW) && !overlap(b[F_RESET], b[F_HBC], HOME_GLOW), "HBC no pisa los de arriba (con resaltado)");
    CHECK(!overlap(b[F_HBC], b[F_REMOTE], HOME_GLOW), "HBC no pisa la franja de abajo");
    CHECK(!overlap(b[F_CLOSE], b[F_RESET], HOME_GLOW) && !overlap(b[F_CLOSE], b[F_MENU], HOME_GLOW), "Close no pisa los botones");
    /* HBC centrado y debajo de los otros dos */
    CHECK(b[F_HBC].x + b[F_HBC].w / 2 == W / 2, "HBC centrado");
    CHECK(b[F_HBC].y >= b[F_MENU].y + b[F_MENU].h, "HBC debajo");
    /* el texto "Homebrew Channel" (253 px a 27 px) entra sin achicarse: el boton deja w - 40 */
    CHECK(b[F_HBC].w - 40 >= 253, "texto Homebrew Channel entra entero");
    /* Si / No de la pregunta no se pisan */
    CHECK(!overlap(b[F_YES], b[F_NO], 5), "Si/No no se pisan");

    /* puntero: centro de cada boton, bordes, y huecos */
    CHECK(pointer_pick(b, 1, b[F_MENU].x + b[F_MENU].w / 2, b[F_MENU].y + b[F_MENU].h / 2) == F_MENU, "puntero en Menu de Wii");
    CHECK(pointer_pick(b, 1, b[F_RESET].x + b[F_RESET].w / 2, b[F_RESET].y + b[F_RESET].h / 2) == F_RESET, "puntero en Reiniciar");
    CHECK(pointer_pick(b, 1, b[F_HBC].x + b[F_HBC].w / 2, b[F_HBC].y + b[F_HBC].h / 2) == F_HBC, "puntero en Homebrew Channel");
    CHECK(pointer_pick(b, 1, b[F_HBC].x, b[F_HBC].y) == F_HBC, "esquina superior izquierda de HBC");
    CHECK(pointer_pick(b, 1, b[F_HBC].x + b[F_HBC].w - 1, b[F_HBC].y + b[F_HBC].h - 1) == F_HBC, "esquina inferior derecha de HBC");
    CHECK(pointer_pick(b, 1, b[F_HBC].x - 1, b[F_HBC].y + 10) != F_HBC, "justo a la izquierda de HBC no es HBC");
    CHECK(pointer_pick(b, 1, b[F_HBC].x + b[F_HBC].w, b[F_HBC].y + 10) != F_HBC, "justo a la derecha de HBC no es HBC");
    CHECK(pointer_pick(b, 1, b[F_CLOSE].x + 20, b[F_CLOSE].y + 20) == F_CLOSE, "puntero en Close");
    CHECK(pointer_pick(b, 1, W / 2, 440) == F_REMOTE, "puntero en la franja de abajo");
    int gap_y = (b[F_MENU].y + b[F_MENU].h + b[F_HBC].y) / 2;
    CHECK(pointer_pick(b, 1, W / 2, gap_y) == -1, "hueco entre filas: nada");
    CHECK(pointer_pick(b, 0, b[F_HBC].x + 10, b[F_HBC].y + 10) == -1, "sin puntero: nada");
    /* cada pixel pertenece a lo sumo a un boton de la pantalla principal */
    int multi = 0;
    for (int y = 0; y < 480; y++) for (int x = 0; x < W; x++) {
        int n = 0;
        for (int k = F_CLOSE; k <= F_REMOTE; k++) n += hit(1, x, y, b[k]);
        if (n > 1) multi++;
    }
    CHECK(multi == 0, "zonas del puntero sin superposicion (%d pixeles con dos)", multi);
}

static void nav_checks(void) {
    #define NAV(f, d) home_nav(f, d, UP, DOWN, LEFT)
    CHECK(NAV(F_MENU, DOWN) == F_HBC, "abajo desde Menu de Wii -> HBC");
    CHECK(NAV(F_RESET, DOWN) == F_HBC, "abajo desde Reiniciar -> HBC");
    CHECK(NAV(F_HBC, UP) == F_MENU, "arriba desde HBC -> Menu de Wii");
    CHECK(NAV(F_HBC, DOWN) == F_REMOTE, "abajo desde HBC -> ajustes del mando");
    CHECK(NAV(F_REMOTE, UP) == F_HBC, "arriba desde la franja -> HBC");
    CHECK(NAV(F_MENU, RIGHT) == F_RESET && NAV(F_RESET, LEFT) == F_MENU, "izquierda/derecha entre Menu y Reiniciar");
    CHECK(NAV(F_MENU, UP) == F_CLOSE && NAV(F_RESET, UP) == F_CLOSE, "arriba -> Close");
    CHECK(NAV(F_CLOSE, DOWN) == F_RESET, "Close abajo -> Reiniciar (como antes)");
    CHECK(NAV(F_HBC, LEFT) == F_HBC && NAV(F_HBC, RIGHT) == F_HBC, "HBC izquierda/derecha se queda");
    /* ajustes y pregunta iguales que antes */
    CHECK(NAV(F_MINUS, DOWN) == F_ON && NAV(F_RECON, DOWN) == F_BACK && NAV(F_BACK, UP) == F_RECON, "ajustes igual");
    CHECK(NAV(F_YES, RIGHT) == F_NO && NAV(F_NO, LEFT) == F_YES, "pregunta igual");
    /* desde cualquier boton de la pantalla principal se llega a HBC con la cruz */
    int seen[F_N] = { 0 }, queue[F_N], qh = 0, qt = 0;
    queue[qt++] = F_MENU; seen[F_MENU] = 1;
    while (qh < qt) {
        int f = queue[qh++];
        unsigned ds[] = { UP, DOWN, LEFT, RIGHT };
        for (int i = 0; i < 4; i++) { int n = NAV(f, ds[i]); if (n >= F_CLOSE && n <= F_REMOTE && !seen[n]) { seen[n] = 1; queue[qt++] = n; } }
    }
    CHECK(seen[F_HBC] && seen[F_RESET] && seen[F_CLOSE] && seen[F_REMOTE], "HBC alcanzable con la cruz");
}

static void exit_checks(void) {
    CHECK(home_exit_for(F_MENU) == HOME_EXIT_MENU, "Si tras Menu de Wii -> menu de la Wii");
    CHECK(home_exit_for(F_RESET) == HOME_EXIT_RESET, "Si tras Reiniciar -> reinicio");
    CHECK(home_exit_for(F_HBC) == HOME_EXIT_HBC, "Si tras Homebrew Channel -> HBC");
    CHECK(HOME_EXIT_MENU != HOME_EXIT_HBC && HOME_EXIT_RESET != HOME_EXIT_HBC && HOME_EXIT_HBC != HOME_EXIT_NONE, "salidas distintas");

    unsigned int w[4] = { 0, 0, 0, 0 };
    CHECK(!home_hbc_stub(w), "sin stub (canal WAD)");
    w[1] = 0x53545542u; w[2] = 0x48415858u;
    CHECK(home_hbc_stub(w), "STUBHAXX en 0x80001804");
    w[1] = 0x53545542u; w[2] = 0x4A4F4449u;
    CHECK(!home_hbc_stub(w), "STUB sin HAXX no alcanza");
    w[1] = 0; w[2] = 0x53545542u; w[3] = 0x48415858u;
    CHECK(home_hbc_stub(w), "stub alternativo (STUB en 0x80001808, HAXX en 0x8000180C)");
    w[2] = 0x53545542u; w[3] = 0;
    CHECK(!home_hbc_stub(w), "alternativo sin HAXX");

    CHECK(home_hbc_title(0) == 0x000100014C554C5AULL, "LULZ primero");
    CHECK(home_hbc_title(1) == 0x000100014F484243ULL, "OHBC segundo");
    CHECK(home_hbc_title(2) == 0x000100014A4F4449ULL, "JODI tercero");
    CHECK(home_hbc_title(3) == 0x0001000148415858ULL, "HAXX cuarto");
    CHECK(HOME_HBC_TITLES == 4 && home_hbc_title(4) == 0, "solo cuatro");
}


/* ---- v1.8.5 r2: glifos de los textos del Homebrew Channel, memoria top_back y foco -1 ---- */
#include <stdlib.h>

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("no se pudo abrir %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) exit(2);
    b[n] = 0; fclose(f);
    return b;
}

/* glifos de una tabla "static const HomeGlyph gX_YY[] = {{cp,...},...};" de home_art.c */
static int font_cps(const char *art, const char *name, int *out, int max) {
    char key[64];
    snprintf(key, sizeof key, "HomeGlyph %s[]", name);
    const char *p = strstr(art, key);
    if (!p) return -1;
    p = strchr(p, '{');
    const char *end = strstr(p, "};");
    int n = 0;
    while (p && p < end) {
        p = strchr(p + 1, '{');
        if (!p || p >= end) break;
        if (n < max) out[n++] = atoi(p + 1);
    }
    return n;
}
static int has_cp(const int *a, int n, int cp) { for (int i = 0; i < n; i++) if (a[i] == cp) return 1; return 0; }

/* siguiente caracter UTF-8 */
static int u8next(const unsigned char **s) {
    unsigned c = **s;
    if (!c) return 0;
    if (c < 0x80) { (*s)++; return (int)c; }
    if ((c & 0xE0) == 0xC0) { int r = (int)(((c & 0x1F) << 6) | ((*s)[1] & 0x3F)); *s += 2; return r; }
    if ((c & 0xF0) == 0xE0) { int r = (int)(((c & 0x0F) << 12) | (((*s)[1] & 0x3F) << 6) | ((*s)[2] & 0x3F)); *s += 3; return r; }
    int r = (int)(((c & 7) << 18) | (((*s)[1] & 0x3F) << 12) | (((*s)[2] & 0x3F) << 6) | ((*s)[3] & 0x3F)); *s += 4; return r;
}

/* lee los 11 textos de "[S_xxx] = { ... }," de wii_home.c, decodificando los escapes octales */
static int read_strings(const char *src, const char *tag, unsigned char out[11][400]) {
    const char *p = strstr(src, tag);
    if (!p) return -1;
    p = strchr(p, '{');
    int n = 0;
    while (n < 11) {
        p = strchr(p + 1, '"');
        if (!p) return n;
        p++;
        int k = 0;
        while (*p && *p != '"') {
            unsigned char c = (unsigned char)*p++;
            if (c == '\\') {
                if (*p >= '0' && *p <= '7') { int v = 0, d = 0; while (d < 3 && *p >= '0' && *p <= '7') { v = v * 8 + (*p++ - '0'); d++; } c = (unsigned char)v; }
                else { char e = *p++; c = e == 'n' ? '\n' : (unsigned char)e; }
            }
            if (k < 399) out[n][k++] = c;
        }
        out[n][k] = 0;
        n++;
    }
    return n;
}

static void glyph_checks(void) {
    static const char *langs[11] = { "en", "es", "fr", "de", "it", "nl", "pt", "ja", "zh-Hans", "zh-Hant", "ko" };
    char *art = slurp("../../source/home_art.c");
    char *src = slurp("../../source/wii_home.c");
    static int f27[4][400], f20[4][400], n27[4], n20[4];
    for (int l = 0; l < 4; l++) {
        char nm[16];
        snprintf(nm, sizeof nm, "g%d_27", l); n27[l] = font_cps(art, nm, f27[l], 400);
        snprintf(nm, sizeof nm, "g%d_20", l); n20[l] = font_cps(art, nm, f20[l], 400);
        CHECK(n27[l] > 0 && n20[l] > 0, "fuente %s leida", nm);
    }
    CHECK(n27[0] == 156, "g0_27 con 156 glifos (%d)", n27[0]);
    CHECK(!has_cp(f27[0], n27[0], 0xE0), "la fuente de 27 px no tiene 'a' grave (U+00E0)");
    static unsigned char s[11][400];
    const char *tags[] = { "[S_ASK_HBC]", "[S_HBC]", "[S_YES]", "[S_NO]" };
    for (int t = 0; t < 4; t++) {
        int n = read_strings(src, tags[t], s);
        CHECK(n == 11, "%s: 11 idiomas (%d)", tags[t], n);
        for (int j = 0; j < n && j < 11; j++) {
            int li = j == 8 ? 1 : j == 9 ? 2 : j == 10 ? 3 : 0, miss27 = 0, miss20 = 0, chars = 0;
            const unsigned char *p = s[j];
            int cp;
            while ((cp = u8next(&p))) {
                if (cp == '\n') continue;
                chars++;
                if (!has_cp(f27[li], n27[li], cp) && !has_cp(f27[0], n27[0], cp)) { miss27++; printf("  falta U+%04X en 27 px\n", cp); }
                if (!has_cp(f20[li], n20[li], cp) && !has_cp(f20[0], n20[0], cp)) miss20++;
            }
            CHECK(chars > 0 && miss27 == 0, "%s %s: 0 glifos faltantes en 27 px (%d)", tags[t], langs[j], miss27);
            if (t == 0) printf("  %s %-7s 27px faltan %d, 20px faltan %d: %s\n", tags[t], langs[j], miss27, miss20, s[j]);
        }
    }
    free(art); free(src);
}

/* modelo del bucle de entrada de home_menu_open (pantalla principal) */
typedef struct { int focus, top; } st_t;
static void step(st_t *s, unsigned d, int ptr_valid, int ptr_hit) {
    int prev = s->focus;
    if (s->focus < 0 || s->focus >= F_N) s->focus = F_MENU;
    if (d & (UP | DOWN | LEFT | RIGHT)) s->focus = home_nav_top(s->focus, d, s->top, UP, DOWN, LEFT);
    if (ptr_valid) { if (ptr_hit >= 0) s->focus = ptr_hit; }
    s->top = home_remember_top(s->top, prev, s->focus);
}
static void top_checks(void) {
    unsigned ds[] = { UP, DOWN, LEFT, RIGHT };
    st_t s;
    /* Reiniciar -> Abajo -> HBC -> Arriba -> Reiniciar */
    s = (st_t){ F_MENU, F_MENU };
    step(&s, RIGHT, 0, -1); CHECK(s.focus == F_RESET, "derecha desde Menu -> Reiniciar");
    step(&s, DOWN, 0, -1);  CHECK(s.focus == F_HBC, "abajo desde Reiniciar -> HBC");
    step(&s, UP, 0, -1);    CHECK(s.focus == F_RESET, "Reiniciar -> HBC -> arriba vuelve a Reiniciar (%d)", s.focus);
    /* Menu de Wii -> Abajo -> HBC -> Arriba -> Menu de Wii */
    s = (st_t){ F_MENU, F_MENU };
    step(&s, DOWN, 0, -1);  CHECK(s.focus == F_HBC, "abajo desde Menu -> HBC");
    step(&s, UP, 0, -1);    CHECK(s.focus == F_MENU, "Menu -> HBC -> arriba vuelve a Menu (%d)", s.focus);
    /* barra de abajo -> Arriba -> HBC -> Arriba -> Menu de Wii (aunque antes se haya pasado por Reiniciar) */
    s = (st_t){ F_MENU, F_MENU };
    step(&s, RIGHT, 0, -1); step(&s, DOWN, 0, -1); step(&s, DOWN, 0, -1);
    CHECK(s.focus == F_REMOTE, "abajo desde HBC -> barra de abajo");
    step(&s, UP, 0, -1);    CHECK(s.focus == F_HBC, "arriba desde la barra -> HBC");
    step(&s, UP, 0, -1);    CHECK(s.focus == F_MENU, "barra -> HBC -> arriba vuelve a Menu (%d)", s.focus);
    /* puntero: pasar por Reiniciar y bajar a HBC con el puntero; arriba vuelve a Reiniciar */
    s = (st_t){ F_MENU, F_MENU };
    step(&s, 0, 1, F_RESET); step(&s, 0, 1, F_HBC);
    step(&s, UP, 0, -1);    CHECK(s.focus == F_RESET, "puntero Reiniciar -> HBC, arriba vuelve a Reiniciar (%d)", s.focus);
    /* izquierda/derecha en HBC no cambian la memoria */
    s = (st_t){ F_RESET, F_MENU };
    step(&s, 0, 0, -1);   /* un cuadro sobre Reiniciar: se recuerda */
    step(&s, DOWN, 0, -1); step(&s, LEFT, 0, -1); step(&s, RIGHT, 0, -1);
    step(&s, UP, 0, -1);    CHECK(s.focus == F_RESET, "HBC izq/der conserva Reiniciar (%d)", s.focus);
    /* cancelar la pregunta (No) vuelve a HBC y conserva la memoria: el dialogo no pasa por la pantalla principal */
    s = (st_t){ F_RESET, F_MENU };
    step(&s, 0, 0, -1);
    step(&s, DOWN, 0, -1);
    s.focus = F_HBC;   /* No: focus = ask */
    step(&s, UP, 0, -1);    CHECK(s.focus == F_RESET, "tras cancelar, arriba desde HBC vuelve a Reiniciar (%d)", s.focus);
    /* foco -1: puntero visible fuera de los botones + cruceta, las cuatro direcciones, sin lectura fuera de rango */
    for (int i = 0; i < 4; i++) {
        for (int start = -3; start <= F_N + 2; start++) {
            if (start >= 0 && start < F_N) continue;
            CHECK(home_nav(start, ds[i], UP, DOWN, LEFT) >= 0 && home_nav(start, ds[i], UP, DOWN, LEFT) < F_N, "home_nav(%d) dentro de rango", start);
            CHECK(home_nav_top(start, ds[i], F_RESET, UP, DOWN, LEFT) == F_MENU, "foco %d -> Menu de Wii", start);
        }
        /* foco -1 -> se toma "Menu de Wii" y desde ahi la cruz: arriba Close, abajo HBC, izquierda Menu, derecha Reiniciar */
        static const int want[4] = { F_CLOSE, F_HBC, F_MENU, F_RESET };
        s = (st_t){ -1, F_MENU };
        step(&s, ds[i], 1, -1);
        CHECK(s.focus == want[i], "foco -1 + cruceta %d -> %d (%d)", i, want[i], s.focus);
        s = (st_t){ -1, F_MENU };
        step(&s, 0, 1, -1);
        CHECK(s.focus == F_MENU && s.top == F_MENU, "foco -1 sin cruceta -> Menu de Wii");
        s = (st_t){ -1, F_MENU };
        step(&s, ds[i], 0, -1);
        CHECK(s.focus >= 0 && s.focus < F_N, "foco -1 sin puntero queda en un boton");
    }
    /* recorrido largo al azar con puntero en huecos: siempre un boton valido despues de la cruz */
    unsigned seed = 12345;
    s = (st_t){ F_MENU, F_MENU };
    int bad = 0;
    for (int i = 0; i < 200000; i++) {
        seed = seed * 1103515245u + 12345u;
        unsigned d = ds[(seed >> 16) & 3];
        int pv = (int)((seed >> 20) & 1), ph = ((seed >> 22) & 3) == 0 ? (int)((seed >> 24) % 5) : -1;
        if (((seed >> 28) & 7) == 0) s.focus = -1;
        step(&s, d, pv, ph);
        if (s.focus < -1 || s.focus >= F_N || (s.top != F_MENU && s.top != F_RESET)) bad++;
        if (home_nav_top(s.focus, UP, s.top, UP, DOWN, LEFT) < 0) bad++;
    }
    CHECK(bad == 0, "200000 pasos al azar sin foco fuera de rango (%d)", bad);
}

int main(void) {
    layout_checks(640);
    layout_checks(854);
    nav_checks();
    exit_checks();
    glyph_checks();
    top_checks();
    printf("%d comprobaciones, %d fallas\nRESULT: %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
