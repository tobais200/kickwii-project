/* Host test (ASan/UBSan) for KickWii v1.8.6 updater (semver + streaming ZIP extractor).
 * ZIP fixtures are created by make-updater-fixtures.py in /tmp/kw-upd-test. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "updater.h"

#define TD "/tmp/kw-upd-test/"
#define APP TD "app/"

static long fsize(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fclose(f);
    return n;
}

static void reset_app(void) {
    remove(APP "boot.dol"); remove(APP "meta.xml");
    remove(APP "boot.dol.tmp"); remove(APP "meta.xml.tmp");
    remove(APP "boot.dol.bak"); remove(APP "meta.xml.bak");
}

/* existing install: boot.dol of 1234 bytes, meta 1.8.6 */
static void seed_app(void) {
    reset_app();
    FILE *f = fopen(APP "boot.dol", "wb");
    assert(f);
    for (int i = 0; i < 1234; i++) fputc(0x5a, f);
    fclose(f);
    f = fopen(APP "meta.xml", "wb");
    assert(f);
    fputs("<app><version>1.8.6</version></app>", f);
    fclose(f);
}

static void assert_untouched(void) {
    assert(fsize(APP "boot.dol") == 1234);
    assert(fsize(APP "boot.dol.tmp") == -1);
    assert(fsize(APP "meta.xml") == (long)strlen("<app><version>1.8.6</version></app>"));
}

static void reject(const char *zip) {
    char err[200] = "";
    char path[256];
    snprintf(path, sizeof(path), TD "%s", zip);
    seed_app();
    int r = updater_extract_zip(path, APP, err, sizeof(err));
    if (r != 0) fprintf(stderr, "expected rejection: %s\n", zip);
    assert(r == 0);
    assert_untouched();
    printf("  rejected %s\n", zip);
}

int main(void) {
    /* 1. Semver comparison */
    assert(updater_cmp_ver("v1.8.7", "1.8.6") > 0);
    assert(updater_cmp_ver("1.8.6", "v1.8.6") == 0);
    assert(updater_cmp_ver("v1.8.5", "1.8.6") < 0);
    assert(updater_cmp_ver("v2.0.0", "1.8.6") > 0);
    assert(updater_cmp_ver("v1.10.0", "1.9.9") > 0);
    assert(updater_cmp_ver("v1.8.6", "1.8.7") < 0);

    /* 2. Extract real kickwii.zip layout (deflate and stored) */
    char err[200] = "";
    reset_app();
    assert(updater_extract_zip(TD "good.zip", APP, err, sizeof(err)) == 1);
    assert(fsize(APP "boot.dol") == 4096);
    FILE *m = fopen(APP "meta.xml", "rb");
    assert(m != NULL);
    char mbuf[64] = "";
    size_t n = fread(mbuf, 1, sizeof(mbuf) - 1, m);
    fclose(m);
    assert(n > 0 && strstr(mbuf, "1.8.7") != NULL);
    reset_app();
    assert(updater_extract_zip(TD "good-stored.zip", APP, err, sizeof(err)) == 1);
    assert(fsize(APP "boot.dol") == 4096);

    /* 3. Bad CRC32 must be rejected and NOT overwrite existing boot.dol */
    seed_app();
    assert(updater_extract_zip(TD "badcrc.zip", APP, err, sizeof(err)) == 0);
    assert_untouched();

    /* 4. Invalid DOL entry point must be rejected */
    reject("baddol.zip");

    /* 5. Bad central-directory boundaries (32-bit signed long on Wii) */
    reject("cd-off-80000000.zip");
    reject("cd-off-ffffffff.zip");
    reject("cd-off-7fffffff.zip");
    reject("cd-sz-zero.zip");
    reject("cd-sz-ffffffff.zip");
    reject("lfh-80000000.zip");
    reject("lfh-ffffffff.zip");
    reject("does-not-exist.zip");

    /* 6. Stream overrun: declared size 4096, deflate stream yields 2 MB -> rejected, no partial file */
    reject("overrun.zip");

    /* 7. Oversized meta.xml (> 256 KB) is not written; boot.dol still updates */
    seed_app();
    assert(updater_extract_zip(TD "bigmeta.zip", APP, err, sizeof(err)) == 1);
    assert(fsize(APP "boot.dol") == 4096);
    assert(fsize(APP "meta.xml") == (long)strlen("<app><version>1.8.6</version></app>"));
    assert(fsize(APP "meta.xml.tmp") == -1);

    printf("test-updater: ALL PASSED\n");
    return 0;
}
