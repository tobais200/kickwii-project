/* tvlink.h - v1.7: cuenta de Kick vinculada como la app oficial de TV.
 * La Wii muestra kick.com/tv/login?uuid=..&code=.. como QR, la app de Kick del telefono lo
 * aprueba y kick.com/api/tv/link/authenticate/<uuid> devuelve el token de sesion de la cuenta.
 * Ese token se manda al pedir el video, asi se abren los VODs solo para suscriptores. */
#ifndef TVLINK_H
#define TVLINK_H
void tvlink_init(void);
int  tvlink_ready(void);              /* hay cuenta vinculada */
const char *tvlink_token(void);       /* NULL sin cuenta */
const char *tvlink_name(void);
const char *tvlink_status(void);
int  tvlink_begin(void);              /* nuevo codigo + URL del QR */
int  tvlink_poll(void);               /* 1 vinculada, 0 esperando, -1 vencido/error, 2 la cuenta guardada ya no vale (vincular otra vez).
                                       * No bloquea: los pedidos a Kick corren en un hilo y esto solo recoge el resultado. */
void tvlink_check_async(void);        /* como tvlink_check pero en segundo plano; el resultado sale por tvlink_poll */
void tvlink_cancel(void);             /* al salir de la pantalla: corta el pedido en curso, sin esperar */
const char *tvlink_url(void);
const char *tvlink_code(void);
void tvlink_logout(void);
void tvlink_rejected(void);           /* Kick rechazo el token: se borra */
int  tvlink_check(void);              /* vuelve a preguntar quien es: 1 ok, 0 rechazado (se borra), -1 sin red */
#endif
