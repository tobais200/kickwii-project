/*
 * updater.c - GitHub latest release checker & HBC self-updater for KickWii.
 * - Queries https://api.github.com/repos/tobais200/kickwii-project/releases/latest
 * - On installed WAD (home_menu_enabled() == 1): shows version notice only, never touches NAND.
 * - On HBC / SD / USB: streams kickwii.zip to a temp file, verifies CRC32 & DOL header,
 *   extracts boot.dol (+ meta.xml) via atomic rename, and prompts to restart.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <zlib.h>
#include <stdint.h>
#include "updater.h"

#ifndef UPDATER_HOST_TEST
#include <gccore.h>
#include <wiiuse/wpad.h>
#include <curl/curl.h>
#include "cacert_pem.h"
#include "tv.h"
#include "wii_home.h"
#include "dlog.h"
#define UPD_T(s) T(s)
#else
#define UPD_T(s) (s)
#endif

/* ---- Semver comparison ("v1.8.6" vs "1.8.7") ---- */
static void parse_ver(const char *s, int v[3]) {
    v[0] = v[1] = v[2] = 0;
    if (!s) return;
    while (*s && !isdigit((unsigned char)*s)) s++;
    sscanf(s, "%d.%d.%d", &v[0], &v[1], &v[2]);
}

int updater_cmp_ver(const char *a, const char *b) {
    int va[3], vb[3], i;
    parse_ver(a, va);
    parse_ver(b, vb);
    for (i = 0; i < 3; i++) {
        if (va[i] != vb[i]) return va[i] > vb[i] ? 1 : -1;
    }
    return 0;
}

/* ---- Minimal streaming ZIP extractor (store + deflate, CRC32 verified) ---- */
static unsigned short rd16(const unsigned char *p) { return (unsigned short)(p[0] | ((unsigned short)p[1] << 8)); }
static unsigned int rd32(const unsigned char *p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}
static unsigned int rd32be(const unsigned char *p) {
    return ((unsigned int)p[0] << 24) | ((unsigned int)p[1] << 16) | ((unsigned int)p[2] << 8) | (unsigned int)p[3];
}

typedef struct {
    unsigned int lfh_off;
    unsigned int comp_sz;
    unsigned int uncomp_sz;
    unsigned int crc;
    unsigned short method;
    int found;
} zip_ent_t;

static int find_entries(FILE *zf, long fsz, zip_ent_t *dol_ent, zip_ent_t *meta_ent) {
    memset(dol_ent, 0, sizeof(*dol_ent));
    memset(meta_ent, 0, sizeof(*meta_ent));
    if (fsz <= 0 || (uint64_t)fsz > 0x7fffffffULL) return 0;
    long back = fsz < 65558L ? fsz : 65558L;
    if (back < 22) return 0;
    unsigned char *tail = malloc((size_t)back);
    if (!tail) return 0;
    if (fseek(zf, fsz - back, SEEK_SET) != 0 || (long)fread(tail, 1, (size_t)back, zf) != back) {
        free(tail); return 0;
    }
    long eocd = -1;
    for (long i = back - 22; i >= 0; i--) {
        if (tail[i] == 0x50 && tail[i + 1] == 0x4b && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
            eocd = i; break;
        }
    }
    if (eocd < 0) { free(tail); return 0; }
    unsigned int cd_sz = rd32(tail + eocd + 12);
    unsigned int cd_off = rd32(tail + eocd + 16);
    free(tail);
    /* v1.8.6: validar en 64 bits sin signo (long es de 32 bits con signo en la Wii) y nunca malloc(0) */
    if (cd_sz == 0 || cd_sz > 256 * 1024) return 0;
    if ((uint64_t)cd_off + (uint64_t)cd_sz > (uint64_t)fsz) return 0;

    unsigned char *cd = malloc(cd_sz);
    if (!cd) return 0;
    if (fseek(zf, (long)cd_off, SEEK_SET) != 0 || fread(cd, 1, cd_sz, zf) != cd_sz) {
        free(cd); return 0;
    }
    unsigned int pos = 0;
    while (pos + 46 <= cd_sz) {
        if (rd32(cd + pos) != 0x02014b50u) break;
        unsigned short method = rd16(cd + pos + 10);
        unsigned int crc = rd32(cd + pos + 16);
        unsigned int csz = rd32(cd + pos + 20);
        unsigned int usz = rd32(cd + pos + 24);
        unsigned short nlen = rd16(cd + pos + 28);
        unsigned short xlen = rd16(cd + pos + 30);
        unsigned short clen = rd16(cd + pos + 32);
        unsigned int lfh = rd32(cd + pos + 42);
        if (pos + 46 + nlen + xlen + clen > cd_sz) break;
        char name[256];
        unsigned short cp = nlen < sizeof(name) - 1 ? nlen : (unsigned short)(sizeof(name) - 1);
        memcpy(name, cd + pos + 46, cp);
        name[cp] = 0;
        zip_ent_t *dst = NULL;
        if (!strcmp(name, "apps/KickWii/boot.dol") || !strcmp(name, "boot.dol")) dst = dol_ent;
        else if (!strcmp(name, "apps/KickWii/meta.xml") || !strcmp(name, "meta.xml")) dst = meta_ent;
        if (dst) {
            dst->lfh_off = lfh; dst->comp_sz = csz; dst->uncomp_sz = usz;
            dst->crc = crc; dst->method = method; dst->found = 1;
        }
        pos += 46 + nlen + xlen + clen;
    }
    free(cd);
    return dol_ent->found;
}

static int extract_one(FILE *zf, long fsz, const zip_ent_t *e, const char *dst_path, int check_dol) {
    unsigned char lfh[30];
    if (fsz <= 0 || (uint64_t)fsz > 0x7fffffffULL) return 0;
    if ((uint64_t)e->lfh_off + 30ULL > (uint64_t)fsz) return 0;
    if (fseek(zf, (long)e->lfh_off, SEEK_SET) != 0 || fread(lfh, 1, 30, zf) != 30) return 0;
    if (rd32(lfh) != 0x04034b50u) return 0;
    unsigned short nlen = rd16(lfh + 26), xlen = rd16(lfh + 28);
    if ((uint64_t)e->lfh_off + 30ULL + nlen + xlen + (uint64_t)e->comp_sz > (uint64_t)fsz) return 0;
    if (fseek(zf, (long)((uint64_t)e->lfh_off + 30ULL + nlen + xlen), SEEK_SET) != 0) return 0;
    if (e->method != 0 && e->method != 8) return 0;
    if (check_dol && (e->uncomp_sz < 256 || e->uncomp_sz > 24u * 1024u * 1024u)) return 0;
    if (!check_dol && e->uncomp_sz > 256u * 1024u) return 0;   /* meta.xml: tope 256 KB */

    FILE *out = fopen(dst_path, "wb");
    if (!out) return 0;

    unsigned char *inb = malloc(16384);
    unsigned char *outb = malloc(16384);
    if (!inb || !outb) { free(inb); free(outb); fclose(out); remove(dst_path); return 0; }

    unsigned long crc = crc32(0L, Z_NULL, 0);
    unsigned int total_out = 0;
    unsigned char hdr256[256];
    unsigned int hdr_got = 0;
    int ok = 1;

    if (e->method == 0) {
        unsigned int rem = e->comp_sz;
        while (rem > 0) {
            unsigned int chunk = rem > 16384 ? 16384 : rem;
            if (fread(inb, 1, chunk, zf) != chunk) { ok = 0; break; }
            if (fwrite(inb, 1, chunk, out) != chunk) { ok = 0; break; }
            crc = crc32(crc, inb, chunk);
            if (hdr_got < 256) {
                unsigned int take = 256 - hdr_got;
                if (take > chunk) take = chunk;
                memcpy(hdr256 + hdr_got, inb, take);
                hdr_got += take;
            }
            total_out += chunk;
            if (total_out > e->uncomp_sz) { ok = 0; break; }
            rem -= chunk;
        }
    } else {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) { ok = 0; }
        else {
            unsigned int rem = e->comp_sz;
            int zret = Z_OK;
            while (ok && zret != Z_STREAM_END) {
                if (zs.avail_in == 0) {
                    if (rem == 0) { ok = 0; break; }
                    unsigned int chunk = rem > 16384 ? 16384 : rem;
                    if (fread(inb, 1, chunk, zf) != chunk) { ok = 0; break; }
                    zs.next_in = inb;
                    zs.avail_in = chunk;
                    rem -= chunk;
                }
                zs.next_out = outb;
                zs.avail_out = 16384;
                zret = inflate(&zs, Z_NO_FLUSH);
                if (zret != Z_OK && zret != Z_STREAM_END) { ok = 0; break; }
                unsigned int have = 16384 - zs.avail_out;
                if (have > 0) {
                    if (fwrite(outb, 1, have, out) != have) { ok = 0; break; }
                    crc = crc32(crc, outb, have);
                    if (hdr_got < 256) {
                        unsigned int take = 256 - hdr_got;
                        if (take > have) take = have;
                        memcpy(hdr256 + hdr_got, outb, take);
                        hdr_got += take;
                    }
                    total_out += have;
                    if (total_out > e->uncomp_sz) { ok = 0; break; }   /* stream corrupto: cortar antes de llenar SD/USB */
                }
            }
            inflateEnd(&zs);
        }
    }

    free(inb);
    free(outb);
    if (fclose(out) != 0) ok = 0;

    if (ok && (total_out != e->uncomp_sz || (unsigned int)crc != e->crc)) ok = 0;
    if (ok && check_dol) {
        /* Basic Wii DOL header sanity: entry point at offset 0xE0 must be in MEM1 (0x80000000..0x817FFFFF). */
        if (hdr_got < 0xE4) ok = 0;
        else {
            unsigned int ep = rd32be(hdr256 + 0xE0);
            if (ep < 0x80000000u || ep >= 0x81800000u) ok = 0;
        }
    }
    if (!ok) remove(dst_path);
    return ok;
}

static int atomic_swap(const char *tmp_path, const char *dst_path) {
    char bak[256];
    snprintf(bak, sizeof(bak), "%s.bak", dst_path);
    remove(bak);
    int had = rename(dst_path, bak) == 0;
    if (rename(tmp_path, dst_path) != 0) {
        if (had) rename(bak, dst_path);
        remove(tmp_path);
        return 0;
    }
    if (had) remove(bak);
    return 1;
}

int updater_extract_zip(const char *zip_path, const char *app_dir, char *err, int esz) {
    if (err && esz > 0) err[0] = 0;
    FILE *zf = fopen(zip_path, "rb");
    if (!zf) {
        if (err) snprintf(err, esz, "%s", UPD_T("No se pudo abrir el archivo descargado."));
        return 0;
    }
    if (fseek(zf, 0, SEEK_END) != 0) { fclose(zf); return 0; }
    long fsz = ftell(zf);
    zip_ent_t dol_ent, meta_ent;
    if (fsz <= 0 || (uint64_t)fsz > 0x7fffffffULL) {
        fclose(zf);
        if (err) snprintf(err, esz, "%s", UPD_T("El ZIP de actualización no contiene boot.dol."));
        return 0;
    }
    if (fsz < 22 || !find_entries(zf, fsz, &dol_ent, &meta_ent)) {
        fclose(zf);
        if (err) snprintf(err, esz, "%s", UPD_T("El ZIP de actualización no contiene boot.dol."));
        return 0;
    }
    char dol_tmp[256], dol_dst[256];
    snprintf(dol_tmp, sizeof(dol_tmp), "%sboot.dol.tmp", app_dir);
    snprintf(dol_dst, sizeof(dol_dst), "%sboot.dol", app_dir);
    if (!extract_one(zf, fsz, &dol_ent, dol_tmp, 1)) {
        fclose(zf);
        if (err) snprintf(err, esz, "%s", UPD_T("Error al extraer o verificar boot.dol."));
        return 0;
    }
    if (!atomic_swap(dol_tmp, dol_dst)) {
        fclose(zf);
        if (err) snprintf(err, esz, "%s", UPD_T("No se pudo reemplazar boot.dol en la SD/USB."));
        return 0;
    }
    if (meta_ent.found) {
        char m_tmp[256], m_dst[256];
        snprintf(m_tmp, sizeof(m_tmp), "%smeta.xml.tmp", app_dir);
        snprintf(m_dst, sizeof(m_dst), "%smeta.xml", app_dir);
        if (extract_one(zf, fsz, &meta_ent, m_tmp, 0)) atomic_swap(m_tmp, m_dst);
    }
    fclose(zf);
    return 1;
}

#ifndef UPDATER_HOST_TEST

#define UPD_API_URL "https://api.github.com/repos/tobais200/kickwii-project/releases/latest"

static char cached_ver[32] = "";
const char *updater_found_ver(void) { return cached_ver; }

/* v1.8.6: ruta con la que se abrio la app (argv[0] del HBC, p. ej. "usb:/apps/KickWii/boot.dol"). */
static char launch_path[256] = "";
void updater_set_launch_path(const char *argv0) {
    launch_path[0] = 0;
    if (argv0) snprintf(launch_path, sizeof(launch_path), "%s", argv0);
}

static int launched_from_usb(void) {
    const char *p = launch_path;
    if (!strncasecmp(p, "usb", 3)) return 1;
    /* algunos loaders anteponen el dispositivo con otro formato; buscar "usb:" al principio */
    return strstr(p, "usb:/") == p || strstr(p, "usb:") == p;
}

/* Elige la carpeta donde reemplazar boot.dol: si se abrio desde USB, usb:/apps/KickWii/ primero;
 * si no, el orden de siempre (SD y despues USB). */
static int updater_pick_dir(char out[96]) {
    char dirs[2][96];
    int nd = fs_data_dirs(TV_APP_NAME, dirs, 1);
    if (nd < 1) return 0;
    memcpy(out, dirs[0], 96);
    if (launched_from_usb()) {
        for (int i = 0; i < nd; i++) {
            if (!strncasecmp(dirs[i], "usb:", 4)) { memcpy(out, dirs[i], 96); return 1; }
        }
        /* la carpeta de arranque en USB, si el dispositivo esta montado */
        const char *slash = strrchr(launch_path, '/');
        if (slash && fs_dev_mounted("usb:/")) {
            size_t n = (size_t)(slash - launch_path) + 1;
            if (n < 96) { memcpy(out, launch_path, n); out[n] = 0; }
        }
    }
    return 1;
}

static size_t dl_write_cb(void *ptr, size_t sz, size_t nm, void *ud) {
    return fwrite(ptr, sz, nm, (FILE *)ud);
}

static int dl_prog_cb(void *ud, curl_off_t dlt, curl_off_t dln, curl_off_t ult, curl_off_t uln) {
    (void)ud; (void)dlt; (void)dln; (void)ult; (void)uln;
    ui_busy_tick();
    u32 bt = in_poll();
    if (bt & WPAD_BUTTON_HOME) { in_home_latch = 1; return 1; }
    if (bt & WPAD_BUTTON_B) return 1;
    return 0;
}

static int download_to_file(const char *url, const char *path, char *err, int esz) {
    if (!sh_net_ready()) {
        snprintf(err, esz, "%s", T("La red no está disponible."));
        return 0;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        snprintf(err, esz, "%s", T("No se pudo crear el archivo temporal en la SD/USB."));
        return 0;
    }
    CURL *c = curl_easy_init();
    if (!c) {
        fclose(f); remove(path);
        snprintf(err, esz, "%s", T("No se pudo iniciar libcurl."));
        return 0;
    }
    char eb[CURL_ERROR_SIZE] = "";
    struct curl_blob ca;
    ca.data = (void *)cacert_pem; ca.len = cacert_pem_size; ca.flags = CURL_BLOB_NOCOPY;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "KickWii/" TV_VERSION);
    curl_easy_setopt(c, CURLOPT_CAINFO_BLOB, &ca);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 6L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 180L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 20L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, dl_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, dl_prog_cb);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, eb);

    CURLcode res = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (fclose(f) != 0) res = CURLE_WRITE_ERROR;
    if (res != CURLE_OK || code < 200 || code >= 300) {
        remove(path);
        if (res == CURLE_ABORTED_BY_CALLBACK) snprintf(err, esz, "%s", T("Descarga cancelada."));
        else if (eb[0]) snprintf(err, esz, "%s", eb);
        else snprintf(err, esz, "HTTP %ld", code);
        return 0;
    }
    return 1;
}

static int fetch_latest_release(char *tag, int tsz, char *zip_url, int usz, char *err, int esz) {
    tag[0] = 0; zip_url[0] = 0; err[0] = 0;
    const char *hdrs[] = { "Accept: application/vnd.github+json", NULL };
    sh_resp_t r;
    sh_request("GET", UPD_API_URL, hdrs, NULL, "KickWii/" TV_VERSION, &r);
    if (r.res != 0 || r.code < 200 || r.code >= 300 || !r.data) {
        snprintf(err, esz, "%s", r.err[0] ? r.err : T("No se pudo consultar GitHub."));
        sh_resp_free(&r);
        return 0;
    }
    const char *root = jws(r.data);
    const char *tv = jget(root, "tag_name");
    if (tv) jstr(tv, tag, tsz);
    const char *assets = jget(root, "assets");
    if (assets) {
        for (const char *a = jarr_first(assets); a; a = jarr_next(a)) {
            char nm[64] = "";
            const char *nv = jget(a, "name");
            if (nv) jstr(nv, nm, sizeof(nm));
            if (!strcasecmp(nm, "kickwii.zip")) {
                const char *uv = jget(a, "browser_download_url");
                if (uv) jstr(uv, zip_url, usz);
                break;
            }
        }
    }
    sh_resp_free(&r);
    if (!tag[0]) {
        snprintf(err, esz, "%s", T("Respuesta de GitHub sin versión."));
        return 0;
    }
    return 1;
}

int updater_screen(void) {
    char tag[32] = "", zip_url[384] = "", err[200] = "";
    sui_busy("KickWii", T("Buscando actualizaciones..."));
    int ok = fetch_latest_release(tag, sizeof(tag), zip_url, sizeof(zip_url), err, sizeof(err));
    sui_busy_end();
    if (!ok) {
        ui_toast(err);
        return 0;
    }
    if (updater_cmp_ver(tag, TV_VERSION) <= 0) {
        cached_ver[0] = 0;
        char msg[160];
        snprintf(msg, sizeof(msg), T("Ya tenés la última versión (v%s)."), TV_VERSION);
        ui_toast(msg);
        return 0;
    }
    snprintf(cached_ver, sizeof(cached_ver), "%s", tag);
    dlog("updater: nueva version %s (actual %s, wad=%d)", tag, TV_VERSION, home_menu_enabled());

    if (home_menu_enabled()) {
        char msg[360];
        snprintf(msg, sizeof(msg),
                 T("Hay una nueva versión disponible: %s (actual: v%s).\n\nComo estás usando el canal instalado (WAD), descargá el nuevo kickwii.wad desde GitHub para actualizar."),
                 tag, TV_VERSION);
        sui_text_view(T("Actualización disponible"), T("B: volver"), msg);
        return 0;
    }

    if (!zip_url[0]) {
        char msg[240];
        snprintf(msg, sizeof(msg), T("Hay una nueva versión (%s), pero no se encontró kickwii.zip en GitHub."), tag);
        sui_text_view(T("Actualización disponible"), T("B: volver"), msg);
        return 0;
    }

    char q[220];
    snprintf(q, sizeof(q), T("Hay una nueva versión: %s (actual: v%s). ¿Descargar y actualizar ahora?"), tag, TV_VERSION);
    if (!sui_confirm(T("Actualización disponible"), q)) return 0;

    char app_dir[96];
    if (!updater_pick_dir(app_dir)) {
        ui_toast(T("No se encontró SD ni USB para guardar la actualización."));
        return 0;
    }
    dlog("updater: carpeta destino %s (arranque: %s)", app_dir, launch_path);
    char zip_tmp[256];
    snprintf(zip_tmp, sizeof(zip_tmp), "%supdate.zip.tmp", app_dir);

    sui_busy("KickWii", T("Descargando actualización..."));
    ok = download_to_file(zip_url, zip_tmp, err, sizeof(err));
    sui_busy_end();
    if (!ok) {
        ui_toast(err);
        return 0;
    }

    sui_busy("KickWii", T("Instalando actualización..."));
    ok = updater_extract_zip(zip_tmp, app_dir, err, sizeof(err));
    remove(zip_tmp);
    sui_busy_end();
    if (!ok) {
        ui_toast(err);
        return 0;
    }

    dlog("updater: actualizado a %s en %s", tag, app_dir);
    char done[260];
    snprintf(done, sizeof(done), T("Actualización instalada (%s). Volvé a abrir KickWii desde el Homebrew Channel."), tag);
    sui_text_view(T("Actualización lista"), T("A/B: salir"), done);
    return 1;
}

#endif
