/* dex_host_test.c - host test for the Rebound OS mini-ART.
 *
 * Compiles kernel/drivers/dex.c + apk.c + deb_inflate.c on the
 * host and actually RUNS the two pure-Java test apps' onCreate
 * methods in the mini-ART, checking the TextView text each one
 * puts on screen. This is the first execution test for Android
 * apps on Rebound: the apps' DEX bytecode really executes here
 * (in the same C code the kernel compiles), it is not a parse
 * check.
 *
 * Build (from ~/workspace/fisixos/OSC):
 *   gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Ikernel -Iboot \
 *       tools/dex_host_test.c kernel/drivers/dex.c \
 *       kernel/drivers/apk.c kernel/drivers/deb_inflate.c \
 *       kernel/drivers/apk_embedded.c -o /tmp/dex_host_test
 *   /tmp/dex_host_test
 *
 * Fixtures (real APKs, read from disk):
 * - tools/rebound-hello/out/ReboundHello.apk — onCreate sets a
 *   TextView to "Hello from Rebound OS"
 * - tools/playemu-hello/out/PlayEmuHello.apk — onCreate sets a
 *   TextView to "Hello from PlayEmu"
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dex.h"
#include "apk.h"

static int g_checks, g_failures;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static uint8_t *read_file(const char *path, uint32_t *len_out)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    buf = malloc((size_t)n);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    *len_out = (uint32_t)n;
    return buf;
}

/* Run one APK's LAUNCHER activity and check the on-screen text. */
static void test_run(const char *apk_path, const char *activity,
                     const char *exp_text)
{
    uint8_t *apk = NULL, *dex = NULL;
    uint32_t apk_len = 0, dex_len = 0;
    apk_info_t info;
    char text[512];
    int rc;
    apk = read_file(apk_path, &apk_len);
    CHECK(apk != NULL);
    if (!apk) return;
    rc = apk_parse(apk, apk_len, &info);
    CHECK(rc == APK_OK);
    dex = malloc(DEX_MAX_SIZE);
    CHECK(dex != NULL);
    if (!dex) { free(apk); return; }
    rc = apk_extract_file(apk, apk_len, "classes.dex", dex,
                          DEX_MAX_SIZE, &dex_len);
    CHECK(rc == APK_OK);
    if (rc == APK_OK) {
        CHECK(dex_len > 0);
        rc = dex_run_activity(dex, dex_len, activity, text, sizeof(text));
        if (rc != DEX_OK)
            printf("  dex error: %s\n", dex_last_error());
        CHECK(rc == DEX_OK);
        CHECK(strcmp(text, exp_text) == 0);
        printf("  ok: %s -> \"%s\"\n", activity, text);
    }
    free(dex);
    free(apk);
}

int main(void)
{
    uint8_t *apk = NULL, *dex = NULL;
    uint32_t apk_len = 0, dex_len = 0;
    char text[512];
    int rc;

    printf("== ReboundHello runs: onCreate executes ==\n");
    test_run("tools/rebound-hello/out/ReboundHello.apk",
             "com.asher.reboundhello.MainActivity",
             "Hello from Rebound OS");

    printf("== PlayEmuHello runs: onCreate executes ==\n");
    test_run("tools/playemu-hello/out/PlayEmuHello.apk",
             "com.asher.playemuhello.MainActivity",
             "Hello from PlayEmu");

    printf("== Negative cases ==\n");
    /* Missing file in the APK. */
    apk = read_file("tools/rebound-hello/out/ReboundHello.apk", &apk_len);
    CHECK(apk != NULL);
    if (apk) {
        dex = malloc(DEX_MAX_SIZE);
        CHECK(dex != NULL);
        if (dex) {
            rc = apk_extract_file(apk, apk_len, "nope.dex", dex,
                                  DEX_MAX_SIZE, &dex_len);
            CHECK(rc == APK_ERR_NO_FILE);
            free(dex);
        }
        /* Unknown activity class. */
        dex = malloc(DEX_MAX_SIZE);
        CHECK(dex != NULL);
        if (dex) {
            rc = apk_extract_file(apk, apk_len, "classes.dex", dex,
                                  DEX_MAX_SIZE, &dex_len);
            CHECK(rc == APK_OK);
            if (rc == APK_OK) {
                rc = dex_run_activity(dex, dex_len,
                                      "com.example.Nope",
                                      text, sizeof(text));
                CHECK(rc == DEX_ERR_NO_CLASS);
                CHECK(dex_last_error()[0] != 0);
                printf("  ok: unknown class -> %s\n", dex_last_error());
                /* Corrupt DEX magic. */
                dex[0] = 'X';
                rc = dex_run_activity(dex, dex_len,
                                      "com.asher.reboundhello.MainActivity",
                                      text, sizeof(text));
                CHECK(rc == DEX_ERR_BAD_DEX);
                /* Truncated DEX. */
                rc = dex_run_activity(dex, 100, 
                                      "com.asher.reboundhello.MainActivity",
                                      text, sizeof(text));
                CHECK(rc == DEX_ERR_BAD_DEX);
            }
            free(dex);
        }
        free(apk);
    }
    /* NULL / empty arguments. */
    CHECK(dex_run_activity(NULL, 10, "com.a.B", text, sizeof(text))
          == DEX_ERR_BAD_ARG);
    CHECK(dex_run_activity((const uint8_t *)"dex\n035\0", 8, "com.a.B",
                           text, sizeof(text)) == DEX_ERR_BAD_DEX);

    printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
