/*
 * input.c - Wiimote (botones + puntero IR), Classic, mando de GameCube (stick =
 * puntero virtual) y teclado USB unificados en bits WPAD_BUTTON_*.
 */
#include "hwcompat.h"
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include <wiikeyboard/keyboard.h>
#include <ogc/lwp.h>
#include <math.h>
#include "tv.h"
#include "wii_fx.h"
#include "dlog.h"
#include "guard.h"
#include "wii_home.h"

static int kb_ok = 0;
static int keyq[64], kq_head = 0, kq_tail = 0;
static u32 inj_btn = 0;
static u32 flush_held = 0;
static int rep_cnt = 0;
static u32 rep_btn = 0;
static u64 rep_t0 = 0, rep_last = 0;
in_ptr_t in_ptr = { 320, 240, 0, 0, 0, 0 };
static float vx = 320, vy = 240;
static int lost_ok = 0; static float lost_vy = 0; static u64 lost_t = 0;   /* r8: chequeo tardio tras perder el IR */
static int ir_edge = 0, ir_was = 0; static u64 ir_edge_t = 0; static float ir_lx = 320;
/* historial corto de muestras IR validas (lienzo + x cruda) para decidir, al perder el IR, si se salio
 * en vertical por el medio (borde) o en diagonal / hacia una esquina (no cuenta) */
#define IRH_N 32
static struct { float vx, vy, rx; u64 t; } irh[IRH_N]; static int irh_n = 0, irh_i = 0;
static u64 vlast = 0;
static int forced = 0;

void input_init(void) {
    WPAD_Init();
    WPAD_SetDataFormat(WPAD_CHAN_ALL, WPAD_FMT_BTNS_ACC_IR);
    WPAD_SetVRes(WPAD_CHAN_ALL, 640, 480);
    PAD_Init();
    kb_ok = KEYBOARD_Init(NULL) >= 0;
    if (kb_ok) KEYBOARD_FlushEvents();
}
void input_shutdown(void) {
    if (kb_ok) { KEYBOARD_Deinit(); kb_ok = 0; }
}

static void push_key(int k) {
    int n = (kq_tail + 1) % 64;
    if (n != kq_head) { keyq[kq_tail] = k; kq_tail = n; }
}
void in_inject_key(int k) { push_key(k); }
void in_inject_btn(u32 b) { inj_btn |= b; }


static u32 map_classic(u32 c) {
    u32 d = c & 0xFFFF;
    if (c & WPAD_CLASSIC_BUTTON_A) d |= WPAD_BUTTON_A;
    if (c & WPAD_CLASSIC_BUTTON_B) d |= WPAD_BUTTON_B;
    if (c & WPAD_CLASSIC_BUTTON_UP) d |= WPAD_BUTTON_UP;
    if (c & WPAD_CLASSIC_BUTTON_DOWN) d |= WPAD_BUTTON_DOWN;
    if (c & WPAD_CLASSIC_BUTTON_LEFT) d |= WPAD_BUTTON_LEFT;
    if (c & WPAD_CLASSIC_BUTTON_RIGHT) d |= WPAD_BUTTON_RIGHT;
    if (c & WPAD_CLASSIC_BUTTON_PLUS) d |= WPAD_BUTTON_PLUS;
    if (c & WPAD_CLASSIC_BUTTON_MINUS) d |= WPAD_BUTTON_MINUS;
    if (c & WPAD_CLASSIC_BUTTON_HOME) d |= WPAD_BUTTON_HOME;
    if (c & WPAD_CLASSIC_BUTTON_X) d |= WPAD_BUTTON_1;
    if (c & WPAD_CLASSIC_BUTTON_Y) d |= WPAD_BUTTON_2;
    return d & 0xFFFF;
}
static u32 map_gc(u16 g) {
    u32 d = 0;
    if (g & PAD_BUTTON_A) d |= WPAD_BUTTON_A;
    if (g & PAD_BUTTON_B) d |= WPAD_BUTTON_B;
    if (g & PAD_BUTTON_UP) d |= WPAD_BUTTON_UP;
    if (g & PAD_BUTTON_DOWN) d |= WPAD_BUTTON_DOWN;
    if (g & PAD_BUTTON_LEFT) d |= WPAD_BUTTON_LEFT;
    if (g & PAD_BUTTON_RIGHT) d |= WPAD_BUTTON_RIGHT;
    if (g & PAD_BUTTON_START) d |= WPAD_BUTTON_PLUS;
    if (g & PAD_TRIGGER_Z) d |= WPAD_BUTTON_MINUS;
    if (g & PAD_BUTTON_X) d |= WPAD_BUTTON_1;
    if (g & PAD_BUTTON_Y) d |= WPAD_BUTTON_2;
    if ((g & PAD_TRIGGER_L) && home_menu_enabled()) d |= WPAD_BUTTON_HOME;   /* v1.8.3: el mando de GameCube no tiene HOME: L abre el menu (solo donde hay menu HOME) */
    return d;
}

#define BTN_DEBOUNCE_MS 300
#define BTN_PENDING_MS  90
#define BTN_LOOKBACK_MS 150
/* Flanco de + y - segun Held propio. Se espera ~90 ms antes de confirmarlo:
   si aparece A u otro boton en esa ventana, o si hubo otro boton en los
   ~150 ms previos, se descarta (el fantasma 4:3 llega solo, un cuadro antes de A). */
typedef struct {
    u32 mask;
    u64 edge_t, pend_t, other_t;
    int was_held, confirm;
} btn_edge_t;
static btn_edge_t plus_e = { WPAD_BUTTON_PLUS };
static btn_edge_t minus_e = { WPAD_BUTTON_MINUS };

static void btn_edge_track(btn_edge_t *e, u32 held, u32 down) {
    u64 now = gettime();
    int h = !!(held & e->mask);
    u32 other = (held | down) & ~e->mask;
    if (other) e->other_t = now;
    e->confirm = 0;

    if (h && !e->was_held) {
        if (!e->edge_t || ticks_to_millisecs(now - e->edge_t) >= BTN_DEBOUNCE_MS)
            e->pend_t = now;
        else
            e->pend_t = 0;
    }
    if (e->pend_t) {
        int other_now = other != 0;
        int other_recent = e->other_t && ticks_to_millisecs(now - e->other_t) < BTN_LOOKBACK_MS;
        int other_before = e->other_t && e->other_t <= e->pend_t &&
            ticks_to_millisecs(e->pend_t - e->other_t) < BTN_LOOKBACK_MS;
        if (other_now || other_recent || other_before) {
            e->pend_t = 0;
        } else if (ticks_to_millisecs(now - e->pend_t) >= BTN_PENDING_MS) {
            e->confirm = 1;
            e->edge_t = now;
            e->pend_t = 0;
        }
    }
    e->was_held = h;
}
static void btn_edge_cancel(btn_edge_t *e) {
    e->pend_t = 0;
    e->confirm = 0;
}
static int btn_edge_take(btn_edge_t *e, u32 d) {
    /* A (u otro) en este muestreo, incluso si se agrego despues de in_poll
       (teclado USB), cancela un flanco pendiente o recien confirmado. */
    if (d & ~e->mask) {
        e->pend_t = 0;
        e->confirm = 0;
        e->other_t = gettime();
        return 0;
    }
    if (!e->confirm) return 0;
    e->confirm = 0;
    return 1;
}
void in_plus_track(u32 held, u32 down) {
    btn_edge_track(&plus_e, held, down);
    btn_edge_track(&minus_e, held, down);
}
void in_plus_cancel(void) { btn_edge_cancel(&plus_e); }
void in_minus_cancel(void) { btn_edge_cancel(&minus_e); }
int in_plus_edge(u32 d) { return btn_edge_take(&plus_e, d); }
int in_minus_edge(u32 d) { return btn_edge_take(&minus_e, d); }

static lwp_t input_owner = LWP_THREAD_NULL;
static int home_pend = 0;   /* v1.8.3: HOME apretado durante una espera (lo consume in_flush): el menu se abre en el in_poll siguiente */
void in_flush(void) {
    /* Despues de un BUSY: el siguiente ScanPads puede volver a entregar
       el A/B que se pulso durante la espera. Se ignoran hasta soltarlos. */
    if (input_owner != LWP_THREAD_NULL && LWP_GetSelf() != input_owner) return;
    guard_beat();
    WPAD_ScanPads();
    PAD_ScanPads();
    hw_drc_scan();
    if ((map_classic(WPAD_ButtonsDown(0)) | map_gc(PAD_ButtonsDown(0)) | hw_drc_btn(0)) & WPAD_BUTTON_HOME) home_pend = 1;
    flush_held = map_classic(WPAD_ButtonsHeld(0)) | map_gc(PAD_ButtonsHeld(0)) | hw_drc_btn(1);
    inj_btn = 0;
    kq_head = kq_tail;
    rep_btn = 0; rep_cnt = 0;
    plus_e.edge_t = plus_e.pend_t = 0;
    plus_e.confirm = 0;
    plus_e.was_held = !!(flush_held & WPAD_BUTTON_PLUS);
    minus_e.edge_t = minus_e.pend_t = 0;
    minus_e.confirm = 0;
    minus_e.was_held = !!(flush_held & WPAD_BUTTON_MINUS);
}

#ifdef KTV_DEMO
u64 demo_noir_until = 0;
#endif
volatile int in_home_latch = 0;   /* HOME visto por quien consumio el flanco (pedidos de red del hilo principal) */
/* v1.8.3: HOME abre el menu HOME de la Wii encima de cualquier pantalla. Quien llama solo ve WPAD_BUTTON_HOME si se
 * eligio salir o reiniciar, y desde ahi en cada llamada, para que todas las capas terminen. */
u32 in_poll(void) {
    u32 d = in_poll_raw();
    if (input_owner != LWP_THREAD_NULL && LWP_GetSelf() != input_owner) return d;
    if (home_exit_mode()) return d | WPAD_BUTTON_HOME;
    if (!home_menu_enabled()) {   /* v1.8.5: zip (HBC o .dol): sin menu HOME, HOME llega tal cual y la app sale como antes */
        home_pend = 0;
        return d;
    }
    if (home_pend || (d & WPAD_BUTTON_HOME)) { home_pend = 0; return home_menu_open(); }
    return d;
}
u32 in_poll_raw(void) {
    if (input_owner == LWP_THREAD_NULL) input_owner = LWP_GetSelf();
    if (LWP_GetSelf() != input_owner) return 0;
    guard_beat();
    wii_fx_tick();
    u32 d, held;
    u64 now;
    WPAD_ScanPads();
    PAD_ScanPads();
    hw_drc_scan();
    d = map_classic(WPAD_ButtonsDown(0)) | map_gc(PAD_ButtonsDown(0)) | hw_drc_btn(0);
    held = map_classic(WPAD_ButtonsHeld(0)) | map_gc(PAD_ButtonsHeld(0)) | hw_drc_btn(1);
#ifdef SHOTTOUR
    { void shottour_tick(void); shottour_tick(); }
#endif
    d |= inj_btn; inj_btn = 0;
    if (flush_held) { d &= ~flush_held; flush_held &= held; }
    in_plus_track(held, d);
    now = gettime();

    /* autorepeticion de la cruceta (400 ms, luego cada 90 ms) */
    u32 dirs = held & (WPAD_BUTTON_UP | WPAD_BUTTON_DOWN | WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT);
    if (dirs != rep_btn) { rep_btn = dirs; rep_t0 = rep_last = now; rep_cnt = 0; }
    else if (dirs && ticks_to_millisecs(now - rep_t0) > 400 && ticks_to_millisecs(now - rep_last) > 90) {
        d |= dirs; rep_last = now; rep_cnt++;
    }

    /* puntero: IR del Wiimote, o stick del mando de GameCube / Classic */
    WPADData *wd = WPAD_Data(0);
#ifdef KTV_DEMO
    {   /* prueba (guion "sinir N"): simula el Wiimote apuntado afuera N segundos, quieto (IR invalido, ultima posicion) */
        static WPADData wdc;
        if (demo_noir_until && wd && gettime() < demo_noir_until) { wdc = *wd; wdc.ir.valid = 0; wd = &wdc; }
    }
#endif
    float dt = vlast ? ticks_to_millisecs(now - vlast) / 16.7f : 1; vlast = now;
    if (dt > 4) dt = 4;
    {   /* interfaz nueva: recordar si el IR se perdio saliendo por el borde de arriba o de abajo (Dolphin y el Wiimote
         * pierden el IR cerca del borde superior: sin esto la banda de scroll de arriba se frenaba tras una fila) */
        int irv = !forced && wd && wd->ir.valid;
        if (irv || forced) {
            ir_edge = 0; ir_was = 1; lost_ok = 0; ir_lx = forced ? 320 : wd->ir.x;
            if (irv) { irh_i = (irh_i + 1) % IRH_N; irh[irh_i].vx = gfx_pointer_x((int)wd->ir.x); irh[irh_i].vy = gfx_pointer_y((int)wd->ir.y);
                       irh[irh_i].rx = wd->ir.x; irh[irh_i].t = now; if (irh_n < IRH_N) irh_n++; }
            else irh_n = 0;
        }
        else if (ir_was) {   /* solo si salio por arriba / abajo lejos de los laterales (esquinas y costados no cuentan).
             * El margen se mide en el IR crudo (0..640 del XFB), igual en 4:3 y 16:9 y simetrico: en Dolphin el IR
             * no pasa de x~582, asi que un margen en el lienzo de 854 no llegaba a la esquina derecha. */
            int mid = ir_lx >= 100 && ir_lx <= FB_W - 100;
            /* r5: tambien se descarta si en los ultimos 300 ms el IR crudo estuvo cerca de un costado
             * (x<160 o x>480 de 640) o si el ultimo tramo (~250 ms) fue mas horizontal que vertical:
             * en diagonal hacia una esquina el IR se pierde por arriba con x todavia en el medio. */
            float rmin = ir_lx, rmax = ir_lx, ox = vx, oy = vy; int k, side = 0, diag = 0;
            for (k = 0; k < irh_n; k++) {
                int j = (irh_i - k + IRH_N) % IRH_N; u32 age = ticks_to_millisecs(now - irh[j].t);
                if (age > 300) break;
                if (irh[j].rx < rmin) rmin = irh[j].rx; if (irh[j].rx > rmax) rmax = irh[j].rx;
                if (age <= 250) { ox = irh[j].vx; oy = irh[j].vy; }
            }
            float ddx = vx - ox, ddy = vy - oy;
            /* r8: salida rapida: con saltos grandes la ultima muestra valida puede quedar a mitad de pantalla
             * (vy=206 subiendo desde 420). Se estima hacia donde iba con (a) la velocidad de las 2 ultimas muestras
             * (llevada a 250 ms), (b) el desplazamiento de los ultimos 250 ms y su proyeccion otros 250 ms, y
             * (c) la posicion que el Wiimote todavia informa en el cuadro sin IR valido (en Dolphin trae el punto
             * nuevo, p. ej. ir.y=13). Sin movimiento (Wiimote apuntado afuera, quieto) nada de esto se cumple. */
            float v2 = 0, hy = 0, hx = 0; int up = 0, dn = 0, hh = 0;
            unsigned gap_ms = irh_n ? (unsigned)ticks_to_millisecs(now - irh[irh_i].t) : 0;
            if (irh_n >= 2) {
                int j0 = irh_i, j1 = (irh_i - 1 + IRH_N) % IRH_N; u32 dtm = ticks_to_millisecs(irh[j0].t - irh[j1].t);
                if (ticks_to_millisecs(now - irh[j0].t) <= 120 && dtm >= 8 && dtm <= 80) v2 = (irh[j0].vy - irh[j1].vy) * 250.f / dtm;
            }
            if (wd && wd->ir.y > -400 && wd->ir.y < 900 && wd->ir.x > -400 && wd->ir.x < 1100) { hx = wd->ir.x; hy = gfx_pointer_y((int)wd->ir.y); hh = 1; }
            side = rmin < 160 || rmax > FB_W - 160 || (hh && (hx < 100 || hx > FB_W - 100) && (hy < 60 || hy > SCR_H - 60));
            diag = fabsf(ddx) > 24 && fabsf(ddx) > 0.6f * fabsf(ddy);
            up = vy < 100 || (vy < SCR_H * 0.6f && (ddy < -120 || v2 < -120 || vy + ddy < 0 || (hh && hy < 40 && hy <= vy - 60 && ddy <= 0)));
            dn = vy >= SCR_H - 60 || (vy > SCR_H * 0.4f && (ddy > 120 || v2 > 120 || vy + ddy >= SCR_H || (hh && hy >= SCR_H - 40 && hy >= vy + 60 && ddy >= 0)));
            ir_was = 0; irh_n = 0;
            ir_edge = (!mid || side || diag || (up && dn)) ? 0 : up ? -1 : dn ? 1 : 0; ir_edge_t = now;
            lost_ok = mid && !side && !diag && !ir_edge; lost_vy = vy; lost_t = now;
#ifdef KTV_DEMO
            dlog("DBG borde: IR perdido en ir.x=%.0f vy=%.0f (x300ms %.0f..%.0f, d250ms %.0f,%.0f v2=%.0f sin_ir=(%.0f,%.0f) side=%d diag=%d hueco=%u ms) -> borde=%d",
                 ir_lx, vy, rmin, rmax, ddx, ddy, v2, hx, hy, side, diag, gap_ms, ir_edge);
#endif
        }
        else if (lost_ok && !forced && wd && ticks_to_millisecs(now - lost_t) <= 250) {
            /* r8: en el cuadro en que se pierde el IR, el Wiimote a veces trae todavia la posicion vieja; en los
             * cuadros siguientes (hasta 250 ms) informa el punto nuevo (en Dolphin ir.y<0 arriba). Si ese punto
             * quedo en el borde de arriba/abajo, lejos de los costados y a >=60 px de la ultima muestra valida,
             * se arranca el modo borde. Apuntado afuera y quieto, la posicion no cambia y no pasa nada. */
            float hx = wd->ir.x, hy = gfx_pointer_y((int)wd->ir.y);
            if (wd->ir.y > -400 && wd->ir.y < 900 && hx >= 100 && hx <= FB_W - 100) {
                int e = hy < 40 && hy <= lost_vy - 60 ? -1 : hy >= SCR_H - 40 && hy >= lost_vy + 60 ? 1 : 0;
                if (e) { ir_edge = e; ir_edge_t = now; lost_ok = 0;
#ifdef KTV_DEMO
                    dlog("DBG borde: sin IR, el Wiimote informa (%.0f,%.0f) a los %u ms (ultima valida vy=%.0f) -> borde=%d", hx, hy, (unsigned)ticks_to_millisecs(now - lost_t), lost_vy, e);
#endif
                }
            }
        }
        if (d) { ir_edge = 0; lost_ok = 0; }   /* cualquier boton corta el scroll por borde */
    }
    if (forced) {
        /* puntero fijado por la prueba automatica */
    } else if (wd && wd->ir.valid) {
        /* el IR esta en coordenadas del XFB; se pasa al lienzo de la zona segura. */
        vx = gfx_pointer_x((int)wd->ir.x); vy = gfx_pointer_y((int)wd->ir.y);
        in_ptr.valid = wd->ir.x >= 0 && wd->ir.x < FB_W; in_ptr.idle = 0;
    } else {
        int sx = PAD_StickX(0), sy = PAD_StickY(0);
        hw_drc_stick(&sx, &sy);   /* Wii U GamePad (inyectado VC) */
        /* Classic left stick: same virtual pointer as the GameCube stick (0 deg = up, 90 = right). */
        if (wd && wd->exp.type == WPAD_EXP_CLASSIC && wd->exp.classic.ljs.mag > 0.15f) {
            float a = wd->exp.classic.ljs.ang * (3.14159265f / 180.f);
            sx = (int)(wd->exp.classic.ljs.mag * sinf(a) * 128.f);
            sy = (int)(wd->exp.classic.ljs.mag * cosf(a) * 128.f);
        }
        if (sx * sx + sy * sy > 20 * 20) {
            vx += sx * 0.09f * dt; vy -= sy * 0.09f * dt;
            in_ptr.valid = 1; in_ptr.idle = 0;
        } else if (in_ptr.valid && in_ptr.virt) {
            if (++in_ptr.idle > 240) in_ptr.valid = 0;   /* se oculta tras ~4 s sin moverse */
        } else in_ptr.valid = in_ptr.virt ? in_ptr.valid : 0;
        in_ptr.virt = 1;
    }
    if (!forced && wd && wd->ir.valid) in_ptr.virt = 0;
    /* interfaz nueva: la cruceta esconde el puntero IR (aunque siga apuntando a la tele / el mouse
       siga encima de Dolphin) para que el foco se vea y A actue sobre lo enfocado; vuelve
       apenas el puntero se mueve ~16 px. Sin esto, con el puntero en pantalla la cruceta
       movia un foco invisible y A no hacia nada. */
    {
        static int dp_hide = 0; static float hx = 0, hy = 0;
        if (!forced && wd && wd->ir.valid && in_ptr.valid) {
            if (d & (WPAD_BUTTON_UP | WPAD_BUTTON_DOWN | WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT)) {
                if (!dp_hide) { hx = vx; hy = vy; } dp_hide = 1;
            } else if (dp_hide && (fabsf(vx - hx) > 16 || fabsf(vy - hy) > 16)) dp_hide = 0;
            if (dp_hide) in_ptr.valid = 0;
        } else if (!(wd && wd->ir.valid)) dp_hide = 0;
    }
    /* interfaz nueva: con el IR perdido, la cruceta gana: el puntero virtual (stick) vuelve al centro y se oculta, asi
     * no queda en un borde scrolleando la pantalla (en Dolphin las flechas tambien mueven el stick del mando GC) */
    if (!forced && !(wd && wd->ir.valid) && (d & (WPAD_BUTTON_UP | WPAD_BUTTON_DOWN | WPAD_BUTTON_LEFT | WPAD_BUTTON_RIGHT))) {
        vx = SCR_W / 2; vy = SCR_H / 2; in_ptr.valid = 0; in_ptr.idle = 0;
    }
#if (defined(POLL_DEMO) && !defined(KEEP_IR)) || defined(NO_IR)
    in_ptr.valid = 0;   /* capturas de prueba: solo botones (sin puntero IR) */
#endif
#ifdef KTV_DEMO
    {   /* prueba: cambios de validez del IR / puntero */
        static int lir = -1, lpv = -1;
        int irv = wd ? wd->ir.valid : -1;
        if (irv != lir || in_ptr.valid != lpv) { dlog("DBG ptr: ir.valid=%d ir=(%.0f,%.0f) vy=%.0f ptr.valid=%d forced=%d", irv, wd ? wd->ir.x : -1.f, wd ? wd->ir.y : -1.f, vy, in_ptr.valid, forced); lir = irv; lpv = in_ptr.valid; }
    }
#endif
    if (vx < 0) vx = 0; if (vx >= SCR_W) vx = SCR_W-1;
    if (vy < 0) vy = 0; if (vy > 479) vy = 479;
    in_ptr.x = (int)vx; in_ptr.y = (int)vy;
    in_ptr.held = held | (d & WPAD_BUTTON_A);

    if (kb_ok) {
        keyboard_event ev;
        while (KEYBOARD_GetEvent(&ev) > 0) {
            if (ev.type != KEYBOARD_PRESSED) continue;
            int s = ev.symbol;
            if (s == KS_BackSpace || s == KS_Delete || s == 0x08 || s == 0x7F) s = 8;
            else if (s == KS_Return || s == KS_KP_Enter || s == 0x0D || s == 0x0A) s = 13;
            else if (s == KS_Escape || s == 0x1B) s = 27;
            else if ((s < 32 || s > 126) && (s < 0xA0 || s > 0xFF)) continue;
            push_key(s);
        }
    }
#ifdef AUTOTEST
    d |= at_hook();
#endif
    return d;
}

/* posicion forzada del puntero (pruebas automaticas) */
int in_ptr_edge(void) { return ir_edge && ticks_to_millisecs(gettime() - ir_edge_t) < 8000 ? ir_edge : 0; }
void in_set_ptr(int x, int y, int valid) { vx = x; vy = y; in_ptr.x = x; in_ptr.y = y; in_ptr.valid = valid; in_ptr.virt = 1; in_ptr.idle = 0; forced = valid; }

#if defined(SHOTTOUR) || defined(KTV_DEMO)
void in_hide_ptr(void) { forced = 1; in_ptr.valid = 0; in_ptr.virt = 1; }
#endif
int in_key(void) {
    if (kq_head == kq_tail) return 0;
    int k = keyq[kq_head];
    kq_head = (kq_head + 1) % 64;
    return k;
}
void in_flush_keys(void) {
    kq_head = kq_tail = 0;
    if (kb_ok) KEYBOARD_FlushEvents();
}
