/*
 * updater.h - In-app GitHub release checker & HBC self-updater (KickWii v1.8.6).
 * Pure semver & ZIP extraction logic is host-testable (UPDATER_HOST_TEST).
 */
#ifndef UPDATER_H
#define UPDATER_H

/* Compare two version strings ("v1.8.6" vs "1.8.7"). Returns >0 if a>b, 0 if equal, <0 if a<b. */
int updater_cmp_ver(const char *a, const char *b);

/* Extract apps/KickWii/boot.dol (and optionally meta.xml) from zip_path into app_dir
 * using streaming zlib inflate + CRC32 verification + atomic rename.
 * Returns 1 on success, 0 on error (err filled). */
int updater_extract_zip(const char *zip_path, const char *app_dir, char *err, int esz);

#ifndef UPDATER_HOST_TEST
/* Cached update status for Settings badge (non-blocking). */
const char *updater_found_ver(void);
/* Guarda argv[0] para que el actualizador HBC escriba en el dispositivo desde el que se abrio (USB o SD). */
void updater_set_launch_path(const char *argv0);
/* Interactive Settings action: checks GitHub latest release, informs WAD users,
 * or downloads & updates boot.dol for HBC/SD/USB users. Returns 1 if app should exit to restart. */
int updater_screen(void);
#endif

#endif
