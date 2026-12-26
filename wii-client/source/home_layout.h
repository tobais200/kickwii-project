/*
 * home_layout.h - v1.8.5: botones del menu HOME (posiciones, navegacion con la cruz y eleccion de salida).
 * Sin dependencias de la Wii, asi las pruebas en PC (tests/host/test-home-menu.c) revisan lo mismo que usa wii_home.c.
 *
 * v1.8.5: ademas de "Menu de Wii" y "Reiniciar" hay un boton "Homebrew Channel" debajo de los dos, centrado.
 * Los dos botones de siempre suben un poco y quedan del mismo tamano; el nuevo es algo mas bajo para que entre
 * entre ellos y la franja de abajo (linea en BOT_Y) sin pisarse, contando el borde celeste del resaltado.
 */
#ifndef HOME_LAYOUT_H
#define HOME_LAYOUT_H

typedef struct { short x, y, w, h; } box_t;

enum { F_CLOSE = 0, F_MENU, F_RESET, F_HBC, F_REMOTE,  F_MINUS, F_PLUS, F_ON, F_OFF, F_RECON, F_BACK,  F_YES, F_NO, F_N };

enum { HOME_EXIT_NONE = 0, HOME_EXIT_MENU, HOME_EXIT_RESET, HOME_EXIT_HBC };

#define HOME_TOP_Y 80         /* linea de arriba */
#define HOME_BOT_Y 383        /* linea de abajo */
#define HOME_GLOW  7          /* cuanto crece / sobresale el resaltado de un boton ovalado */

/* las medidas son las de la pantalla 4:3 de 640; en 16:9 las posiciones se estiran y los botones no */
static inline int home_X(int x, int scr_w) { return x * scr_w / 640; }

static inline void home_layout(box_t *b, int scr_w, int scr_h) {
    b[F_CLOSE] = (box_t){ (short)(scr_w - 16 - 188), 27, 188, 50 };
    b[F_MENU]  = (box_t){ (short)(home_X(175, scr_w) - 139), 116, 278, 110 };
    b[F_RESET] = (box_t){ (short)(home_X(465, scr_w) - 139), 116, 278, 110 };
    b[F_HBC]   = (box_t){ (short)(scr_w / 2 - 180), 248, 360, 88 };
    b[F_REMOTE] = b[F_BACK] = (box_t){ 0, HOME_BOT_Y + 1, (short)scr_w, (short)(scr_h - HOME_BOT_Y - 1) };
    b[F_YES] = (box_t){ (short)(scr_w / 2 - 142 - 128), 307, 256, 66 };
    b[F_NO]  = (box_t){ (short)(scr_w / 2 + 142 - 128), 307, 256, 66 };
    /* los de ajustes se calculan en wii_home.c (dependen del mando) */
}

/* cruz: arriba, abajo, izquierda, derecha. d = bits de direccion (mismos valores que WPAD_BUTTON_*) */
static inline int home_nav(int f, unsigned d, unsigned up, unsigned down, unsigned left) {
    static const signed char to[F_N][4] = {
        [F_CLOSE] = { F_CLOSE, F_RESET, F_CLOSE, F_CLOSE }, [F_MENU] = { F_CLOSE, F_HBC, F_MENU, F_RESET },
        [F_RESET] = { F_CLOSE, F_HBC, F_MENU, F_RESET },    [F_HBC] = { F_MENU, F_REMOTE, F_HBC, F_HBC },
        [F_REMOTE] = { F_HBC, F_REMOTE, F_REMOTE, F_REMOTE },
        [F_MINUS] = { F_MINUS, F_ON, F_MINUS, F_PLUS },     [F_PLUS] = { F_PLUS, F_OFF, F_MINUS, F_PLUS },
        [F_ON] = { F_MINUS, F_RECON, F_ON, F_OFF },         [F_OFF] = { F_PLUS, F_RECON, F_ON, F_OFF },
        [F_RECON] = { F_ON, F_BACK, F_RECON, F_RECON },     [F_BACK] = { F_RECON, F_BACK, F_BACK, F_BACK },
        [F_YES] = { F_YES, F_YES, F_YES, F_NO },            [F_NO] = { F_NO, F_NO, F_YES, F_NO } };
    if (f < 0 || f >= F_N) return F_MENU;   /* ningun boton con el foco (p. ej. -1): la cruz arranca desde "Menu de Wii" */
    return to[f][d & up ? 0 : d & down ? 1 : d & left ? 2 : 3];
}

/* v1.8.5: Arriba desde "Homebrew Channel" vuelve al boton de arriba que tenia el foco antes ("Menu de Wii" o "Reiniciar").
 * top = el ultimo de esos dos que tuvo el foco; al abrir el menu, o al subir desde la barra de abajo, es "Menu de Wii". */
static inline int home_nav_top(int f, unsigned d, int top, unsigned up, unsigned down, unsigned left) {
    if (f < 0 || f >= F_N) return F_MENU;
    if (f == F_HBC && (d & up) && (top == F_MENU || top == F_RESET)) return top;
    return home_nav(f, d, up, down, left);
}
static inline int home_remember_top(int top, int prev, int now) {
    if (now == F_MENU || now == F_RESET) return now;          /* cruz izquierda/derecha o puntero sobre uno de los dos */
    if (now == F_HBC && prev == F_REMOTE) return F_MENU;      /* se subio desde la barra de abajo */
    return top == F_RESET ? F_RESET : F_MENU;                 /* incluye now < 0: ningun boton, se conserva */
}

/* "Si" en la pregunta: que salida corresponde al boton que la abrio */
static inline int home_exit_for(int ask) {
    return ask == F_MENU ? HOME_EXIT_MENU : ask == F_HBC ? HOME_EXIT_HBC : HOME_EXIT_RESET;
}

/* ------------------------------------------------------------------ volver al Homebrew Channel */
/* stub de recarga del Homebrew Channel, igual que lo mira libogc (__reload / __syscall_exit):
 * "STUB" en 0x80001804 y "HAXX" en 0x80001808, o "STUB" en 0x80001808 y "HAXX" en 0x8000180C.
 * w = las cuatro palabras desde 0x80001800. */
static inline int home_hbc_stub(const volatile unsigned int *w) {
    if (w[1] == 0x53545542u && w[2] == 0x48415858u) return 1;
    if (w[2] == 0x53545542u && w[3] == 0x48415858u) return 1;
    return 0;
}

/* v1.8.6: la pantalla de datos de guardado ("Creating a save file...") solo aparece en el canal WAD instalado.
 * Es el canal WAD si no hay stub de recarga del Homebrew Channel (abierta desde el HBC siempre lo hay) y el titulo
 * en ejecucion es el propio (ES_GetTitleID == own, KCKW). Un .dol suelto (Dolphin) no tiene stub pero ES_GetTitleID
 * falla o da otro titulo, asi que tampoco la muestra.
 * hbc_stub: home_hbc_stub(...); es_ret: lo que devolvio ES_GetTitleID; tid: el titulo leido; own: TV_TITLE_ID. */
static inline int home_save_screen_wad(int hbc_stub, int es_ret, unsigned long long tid, unsigned long long own) {
    if (hbc_stub) return 0;
    if (es_ret < 0) return 0;
    return tid == own;
}

/* canales Homebrew Channel conocidos, en el orden en que se prueban: LULZ, OHBC, JODI, HAXX */
#define HOME_HBC_TITLES 4
static inline unsigned long long home_hbc_title(int i) {
    static const unsigned long long ids[HOME_HBC_TITLES] = {
        0x000100014C554C5AULL, 0x000100014F484243ULL, 0x000100014A4F4449ULL, 0x0001000148415858ULL };
    return i >= 0 && i < HOME_HBC_TITLES ? ids[i] : 0;
}
#endif
