/* dlog.h - registro de diagnostico en sd:/apps/KickWii/log.txt.
   Cualquier hilo puede llamar dlog(); dlog_flush escribe a la SD (hilo principal y hilo del log, serializado con un mutex). */
#ifndef DLOG_H
#define DLOG_H
void dlog_init(int sd_ok);                 /* rota log.txt -> log-anterior.txt y abre uno nuevo */
void dlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void dlog_flush(int force);                /* vuelca el buffer cada ~2 s; force=1 escribe ya (salida) */
int  dlog_enabled(void);
void dlog_host(const char *url, char *out, int sz);   /* solo el host (nunca el token de la URL) */
#endif
