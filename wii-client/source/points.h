/* points.h - KickWii v1.8: puntos del canal (saldo) y recompensas diarias (Daily Rewards) con boton manual.
 * Solo con la Cuenta TV (tvlink) y en directos: nunca en VODs/clips ni con solo el login web.
 * Los pedidos van en un hilo propio (prioridad 60): la UI nunca espera a la red. */
#ifndef KICK_POINTS_H
#define KICK_POINTS_H
#include <stddef.h>

typedef struct {
    int  total;          /* desafios en la lista */
    int  claimable;      /* 1: hay una recompensa lista para reclamar */
    char id[64];         /* id del desafio reclamable ("" si no hay) */
    char name[64];       /* nombre del desafio (puede venir vacio) */
} pts_chal_t;

/* Partes puras (tests de host) */
int  points_url_settings(const char *slug, char *out, size_t cap);   /* kick.com/api/v2/channels/{slug}/channel-points/channel-settings */
int  points_url_balance(const char *slug, char *out, size_t cap);    /* kick.com/api/v2/channels/{slug}/points */
int  points_url_challenges(char *out, size_t cap);                   /* web.kick.com/api/v1/gamification/challenges */
int  points_url_claim(const char *id, char *out, size_t cap);        /* web.kick.com/api/v1/gamification/challenges/{id}/claim */
int  points_parse_settings(const char *json, int *enabled);          /* 1 = data.channel_points_enabled leido */
int  points_parse_balance(const char *json, long *balance);          /* 1 = data.points leido (saturado) */
int  points_parse_challenges(const char *json, pts_chal_t *out);     /* 1 = data[] valido (con o sin reclamable) */
/* 1 = reclamada (name = winner.name si viene); 0 = error de Kick (code); -1 = respuesta rara */
int  points_parse_claim(const char *json, char *name, int namesz, char *code, int codesz);

/* Uso desde el reproductor */
void points_set_channel(const char *slug);    /* directo nuevo (NULL o "" = ninguno) */
void points_stop(void);                       /* salir del directo: corta el pedido en curso, sin esperar */
void points_tick(int active);                 /* una vuelta del bucle; active = directo en pantalla con Cuenta TV vinculada */
int  points_visible(void);                    /* 1: mostrar el saldo */
long points_balance(void);
int  points_claimable(void);                  /* 1: hay recompensa y no se esta reclamando */
int  points_claiming(void);
int  points_claim(void);                      /* boton "Reclamar recompensa": 1 = pedido encolado (nunca automatico) */
const char *points_take_toast(void);          /* mensaje para mostrar una vez (o NULL) */
#endif
