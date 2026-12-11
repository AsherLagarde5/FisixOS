/* apk_host_test.c - host test for the Rebound OS APK inspector.
 *
 * Compiles kernel/drivers/apk.c + deb_inflate.c on the host and
 * checks the parser against real APKs. Ground truth is aapt2
 * (`aapt2 dump badging`) — the expected values below were taken
 * from aapt2 output, not from the parser itself.
 *
 * Build (from ~/workspace/fisixos/OSC):
 *   gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Ikernel -Iboot \
 *       tools/apk_host_test.c kernel/drivers/apk.c \
 *       kernel/drivers/deb_inflate.c -o /tmp/apk_host_test
 *   /tmp/apk_host_test
 *
 * Fixtures (all real APKs, all read from disk):
 * - tools/rebound-hello/out/ReboundHello.apk — Android 13 test app
 *   built for this job (targetSdk 33, no Play Services, no native)
 * - /tmp/ReboundHello-deflated.apk — same app, manifest re-packed
 *   deflated (exercises the same inflate path with a new layout)
 * - ~/workspace/android-3d-shooter/VoidStrike-v1.0.apk
 * - ~/workspace/luna-launcher/Luna-Launcher-v1.0.apk
 * - ~/workspace/dog-translator/app-debug.apk
 * - ~/workspace/sound-cam/SoundCam-v2.0.apk
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static int has_perm(const apk_info_t *info, const char *perm)
{
    int i;
    for (i = 0; i < info->perm_count; i++)
        if (strcmp(info->permissions[i], perm) == 0) return 1;
    return 0;
}

static int has_feature(const apk_info_t *info, const char *feat)
{
    int i;
    for (i = 0; i < info->feature_count; i++)
        if (strcmp(info->features[i], feat) == 0) return 1;
    return 0;
}

static void test_apk(const char *path, const char *exp_pkg,
                     int exp_vc, const char *exp_vn,
                     int exp_min, int exp_target,
                     apk_verdict_t exp_verdict)
{
    uint8_t *data;
    uint32_t len = 0;
    apk_info_t info;
    int rc;
    char desc[512];
    data = read_file(path, &len);
    CHECK(data != NULL);
    if (!data) { printf("  (could not read %s)\n", path); return; }
    rc = apk_parse(data, len, &info);
    CHECK(rc == APK_OK);
    if (rc != APK_OK) { free(data); return; }
    CHECK(strcmp(info.package, exp_pkg) == 0);
    CHECK(info.version_code == exp_vc);
    CHECK(strcmp(info.version_name, exp_vn) == 0);
    CHECK(info.min_sdk == exp_min);
    CHECK(info.target_sdk == exp_target);
    CHECK(info.has_manifest == 1);
    CHECK(info.has_dex == 1);
    CHECK(apk_assess(&info) == exp_verdict);
    apk_describe(&info, desc, sizeof(desc));
    CHECK(strstr(desc, exp_pkg) != NULL);
    CHECK(strstr(desc, apk_verdict_str(exp_verdict)) != NULL);
    printf("  ok: %s\n", desc);
    free(data);
}

int main(void)
{
    uint8_t *data;
    uint32_t len = 0;
    apk_info_t info;
    int rc;
    char desc[512];

    printf("== ReboundHello (Android 13 test app, targetSdk 33) ==\n");
    test_apk("tools/rebound-hello/out/ReboundHello.apk",
             "com.asher.reboundhello", 1, "1.0", 24, 33,
             APK_VERDICT_CANDIDATE);
    data = read_file("tools/rebound-hello/out/ReboundHello.apk", &len);
    CHECK(data != NULL);
    if (data) {
        rc = apk_parse(data, len, &info);
        CHECK(rc == APK_OK);
        CHECK(info.activity_count == 1);
        CHECK(strcmp(info.activities[0],
                     "com.asher.reboundhello.MainActivity") == 0);
        CHECK(info.activity_launcher[0] == 1);
        CHECK(info.perm_count == 0);
        CHECK(info.abi_count == 0);
        CHECK(info.needs_play_services == 0);
        free(data);
    }

    printf("== ReboundHello, deflated-manifest repack ==\n");
    test_apk("/tmp/ReboundHello-deflated.apk",
             "com.asher.reboundhello", 1, "1.0", 24, 33,
             APK_VERDICT_CANDIDATE);

    printf("== VoidStrike 3D (targetSdk 34) ==\n");
    test_apk("/home/hatch/workspace/android-3d-shooter/VoidStrike-v1.0.apk",
             "com.asher.voidstrike", 1, "1.0", 26, 34,
             APK_VERDICT_CANDIDATE);
    data = read_file("/home/hatch/workspace/android-3d-shooter/VoidStrike-v1.0.apk", &len);
    CHECK(data != NULL);
    if (data) {
        rc = apk_parse(data, len, &info);
        CHECK(rc == APK_OK);
        CHECK(has_feature(&info, "android.hardware.touchscreen"));
        CHECK(info.activity_count == 1);
        CHECK(info.activity_launcher[0] == 1);
        free(data);
    }

    printf("== Luna Launcher (Play Services + arm64 native) ==\n");
    test_apk("/home/hatch/workspace/luna-launcher/Luna-Launcher-v1.0.apk",
             "com.luna.launcher", 1, "1.0", 26, 34,
             APK_VERDICT_NEEDS_PLAY_SERVICES);
    data = read_file("/home/hatch/workspace/luna-launcher/Luna-Launcher-v1.0.apk", &len);
    CHECK(data != NULL);
    if (data) {
        rc = apk_parse(data, len, &info);
        CHECK(rc == APK_OK);
        CHECK(info.perm_count == 8);
        CHECK(has_perm(&info, "android.permission.INTERNET"));
        CHECK(has_perm(&info, "android.permission.READ_CALENDAR"));
        CHECK(info.abi_count == 1);
        CHECK(strcmp(info.abis[0], "arm64-v8a") == 0);
        CHECK(info.needs_play_services == 1);
        CHECK(info.activity_count == 5);
        CHECK(info.activity_launcher[0] == 1);
        free(data);
    }

    printf("== Dog Translator (RECORD_AUDIO, targetSdk 34) ==\n");
    test_apk("/home/hatch/workspace/dog-translator/app-debug.apk",
             "com.asher.dogtranslator", 2, "1.1", 26, 34,
             APK_VERDICT_CANDIDATE);
    data = read_file("/home/hatch/workspace/dog-translator/app-debug.apk", &len);
    CHECK(data != NULL);
    if (data) {
        rc = apk_parse(data, len, &info);
        CHECK(rc == APK_OK);
        CHECK(info.perm_count == 1);
        CHECK(has_perm(&info, "android.permission.RECORD_AUDIO"));
        CHECK(has_feature(&info, "android.hardware.microphone"));
        free(data);
    }

    printf("== SoundCam v2.0 (no versionCode in manifest, targetSdk 35) ==\n");
    test_apk("/home/hatch/workspace/sound-cam/SoundCam-v2.0.apk",
             "com.asher.soundcam", -1, "", 26, 35,
             APK_VERDICT_CANDIDATE);
    data = read_file("/home/hatch/workspace/sound-cam/SoundCam-v2.0.apk", &len);
    CHECK(data != NULL);
    if (data) {
        rc = apk_parse(data, len, &info);
        CHECK(rc == APK_OK);
        CHECK(info.perm_count == 2);
        CHECK(has_perm(&info, "android.permission.CAMERA"));
        CHECK(has_perm(&info, "android.permission.RECORD_AUDIO"));
        free(data);
    }

    printf("== Negative cases ==\n");
    {
        static const uint8_t empty_buf[1] = { 0 };
        static const uint8_t text_buf[] = "hello world, not an apk";
        rc = apk_parse(empty_buf, 0, &info);
        CHECK(rc == APK_ERR_BAD_ARG);
        rc = apk_parse(text_buf, sizeof(text_buf) - 1, &info);
        CHECK(rc == APK_ERR_BAD_ZIP);
        rc = apk_parse(NULL, 10, &info);
        CHECK(rc == APK_ERR_BAD_ARG);
    }
    /* A valid ZIP with no manifest. */
    {
        FILE *f = fopen("/tmp/apk_no_manifest.zip", "wb");
        CHECK(f != NULL);
        if (f) {
            /* Minimal empty ZIP: EOCD only, no entries. */
            static const uint8_t eocd[22] = {
                0x50, 0x4b, 0x05, 0x06,
                0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
            };
            fwrite(eocd, 1, sizeof(eocd), f);
            fclose(f);
        }
        data = read_file("/tmp/apk_no_manifest.zip", &len);
        CHECK(data != NULL);
        if (data) {
            rc = apk_parse(data, len, &info);
            CHECK(rc == APK_ERR_NO_MANIFEST);
            free(data);
        }
    }
    /* Truncated APK: first 100 bytes only. */
    data = read_file("tools/rebound-hello/out/ReboundHello.apk", &len);
    CHECK(data != NULL);
    if (data) {
        rc = apk_parse(data, 100, &info);
        CHECK(rc != APK_OK);
        apk_describe(&info, desc, sizeof(desc));
        free(data);
    }

    printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
