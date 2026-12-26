/* test-save-wad.c - pruebas en PC (ASan/UBSan) de KickWii v1.8.6: la pantalla de datos de guardado solo en el canal WAD
 * (home_save_screen_wad en home_layout.h, la misma funcion que usa home_first_run en wii_home.c).
 * Combina la deteccion del stub del Homebrew Channel (home_hbc_stub) con ES_GetTitleID y el titulo leido. */
#include <stdio.h>
#include <string.h>
#include "home_layout.h"

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define KCKW 0x000100014B434B57ULL   /* canal KickWii */
#define TTVW 0x0001000154545657ULL   /* canal TwitchWii (otro titulo) */
#define HAXX 0x0001000148415858ULL
#define LULZ 0x000100014C554C5AULL
#define OHBC 0x000100014F484243ULL
#define JODI 0x000100014A4F4449ULL
#define MENU 0x0000000100000002ULL
#define STUB 0x53545542u
#define HAXXW 0x48415858u

int main(void) {
    /* casos pedidos, con el stub ya interpretado */
    CHECK(home_save_screen_wad(1, 0, HAXX, KCKW) == 0, "stub=1 + titulo HBC");
    CHECK(home_save_screen_wad(1, 0, KCKW, KCKW) == 0, "stub=1 + titulo KCKW");
    CHECK(home_save_screen_wad(0, 0, 0, KCKW) == 0, "stub=0 + titulo 0");
    CHECK(home_save_screen_wad(0, 0, HAXX, KCKW) == 0, "stub=0 + titulo HBC");
    CHECK(home_save_screen_wad(0, 0, KCKW, KCKW) == 1, "stub=0 + titulo KCKW (canal WAD)");
    CHECK(home_save_screen_wad(0, -1017, 0, KCKW) == 0, "ES_GetTitleID error (.dol en Dolphin: -1017)");
    CHECK(home_save_screen_wad(0, -1017, KCKW, KCKW) == 0, "ES_GetTitleID error aunque tid quede KCKW");
    CHECK(home_save_screen_wad(1, -1017, KCKW, KCKW) == 0, "stub=1 y ES_GetTitleID error");
    CHECK(home_save_screen_wad(0, 0, TTVW, KCKW) == 0, "otro canal (TTVW)");
    CHECK(home_save_screen_wad(0, 0, MENU, KCKW) == 0, "menu de la Wii");
    CHECK(home_save_screen_wad(0, 0, LULZ, KCKW) == 0, "LULZ");
    CHECK(home_save_screen_wad(0, 0, OHBC, KCKW) == 0, "OHBC");
    CHECK(home_save_screen_wad(0, 0, JODI, KCKW) == 0, "JODI");
    CHECK(home_save_screen_wad(0, 1, KCKW, KCKW) == 1, "ES_GetTitleID > 0 cuenta como ok");
    CHECK(home_save_screen_wad(0, 0, KCKW ^ 1ULL, KCKW) == 0, "titulo parecido pero distinto");
    CHECK(home_save_screen_wad(0, 0, KCKW ^ (1ULL << 32), KCKW) == 0, "mismo codigo, otro tipo de titulo");
    CHECK(home_save_screen_wad(2, 0, KCKW, KCKW) == 0, "stub distinto de 0");

    /* con las palabras reales de 0x80001800: stub viejo, stub nuevo, sin stub */
    struct { unsigned int w[4]; int stub; const char *name; } mem[] = {
        { { 0, STUB, HAXXW, 0 }, 1, "stub viejo" },
        { { 0, 0, STUB, HAXXW }, 1, "stub nuevo" },
        { { 0, 0, 0, 0 }, 0, "sin stub" },
        { { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu }, 0, "memoria sin stub" },
        { { 0, HAXXW, STUB, 0 }, 0, "palabras al reves" },
    };
    const unsigned long long tids[] = { 0, HAXX, LULZ, OHBC, JODI, MENU, TTVW, KCKW, KCKW ^ 1ULL };
    const int rets[] = { -1017, -1, 0, 1 };
    for (unsigned m = 0; m < sizeof mem / sizeof mem[0]; m++) {
        int stub = home_hbc_stub(mem[m].w);
        CHECK(stub == mem[m].stub, "%s: stub %d", mem[m].name, stub);
        for (unsigned i = 0; i < sizeof tids / sizeof tids[0]; i++)
            for (unsigned k = 0; k < sizeof rets / sizeof rets[0]; k++) {
                int want = !mem[m].stub && rets[k] >= 0 && tids[i] == KCKW;
                int got = home_save_screen_wad(stub, rets[k], tids[i], KCKW);
                CHECK(got == want, "%s tid %016llx es %d: %d != %d", mem[m].name, tids[i], rets[k], got, want);
            }
    }

    /* barrido: cualquier combinacion coincide con la definicion */
    unsigned seed = 777;
    for (int i = 0; i < 100000; i++) {
        seed = seed * 1103515245u + 12345u;
        int stub = (int)((seed >> 16) % 3) - 1;          /* -1, 0, 1 */
        int es = (int)((seed >> 8) % 7) - 3;             /* -3..3 */
        unsigned long long tid = ((seed >> 20) & 3) == 0 ? KCKW : ((unsigned long long)seed << 17) ^ i;
        int want = stub == 0 && es >= 0 && tid == KCKW;
        /* stub se usa como booleano: cualquier valor distinto de 0 significa "hay stub" */
        if (stub != 0) want = 0;
        CHECK(home_save_screen_wad(stub, es, tid, KCKW) == want, "barrido %d stub %d es %d tid %llx", i, stub, es, tid);
    }
    printf("%d comprobaciones, %d fallas\nRESULT: %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
