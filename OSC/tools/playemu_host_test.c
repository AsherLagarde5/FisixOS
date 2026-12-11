/* playemu_host_test.c - host test for PlayEmu, the fake Google
 * Play Services for Rebound OS.
 *
 * Compiles kernel/drivers/playemu.c + apk.c + deb_inflate.c on
 * the host and checks:
 *  - presence + version lies (gms/gsf packages, claimed version)
 *  - GoogleApiAvailability (SUCCESS on, SERVICE_MISSING off)
 *  - every stub API returns its documented honest code
 *  - verdict re-judgement: a GMS-only app becomes PLAYEMU_COVERED
 *    with PlayEmu on, stays NEEDS_PLAY_SERVICES with it off, and
 *    apps with native code are still NEEDS_NATIVE_ABI (PlayEmu
 *    covers GMS, not .so files)
 *
 * Build (from ~/workspace/fisixos/OSC):
 *   gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Ikernel -Iboot \
 *       tools/playemu_host_test.c kernel/drivers/playemu.c \
 *       kernel/drivers/apk.c kernel/drivers/deb_inflate.c \
 *       -o /tmp/playemu_host_test
 *   /tmp/playemu_host_test
 *
 * Note: the host build has no FISIX_MOBILE define, so PlayEmu
 * defaults OFF here (same as plain FisixOS); the test enables
 * it explicitly. On Rebound (--mobile) it defaults ON.
 *
 * Fixtures (real APKs, read from disk):
 * - tools/playemu-hello/out/PlayEmuHello.apk — GMS-only test app
 *   (targetSdk 33, uses-library com.google.android.gms, no native)
 * - tools/rebound-hello/out/ReboundHello.apk — no GMS at all
 * - ~/workspace/luna-launcher/Luna-Launcher-v1.0.apk — GMS + arm64
 * - Cortana is not re-tested here (apk_host_test.c covers it);
 *   it is GMS + native, so the same NEEDS_NATIVE_ABI rule applies.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "playemu.h"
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

static int parse_apk(const char *path, apk_info_t *info)
{
    uint8_t *data;
    uint32_t len = 0;
    int rc;
    data = read_file(path, &len);
    if (!data) { printf("  (could not read %s)\n", path); return 0; }
    rc = apk_parse(data, len, info);
    free(data);
    return rc == APK_OK;
}

int main(void)
{
    apk_info_t info;
    playemu_location_t loc;
    char buf[256];
    char token[64];
    int rc;

    printf("== Default state (host build, no FISIX_MOBILE: off) ==\n");
    CHECK(playemu_is_enabled() == 0);
    CHECK(playemu_availability() == PLAYEMU_AVAIL_SERVICE_MISSING);
    CHECK(strcmp(playemu_availability_str(PLAYEMU_AVAIL_SERVICE_MISSING),
                "SERVICE_MISSING") == 0);
    CHECK(playemu_package_present(PLAYEMU_GMS_PACKAGE) == 0);
    CHECK(playemu_package_present(PLAYEMU_GSF_PACKAGE) == 0);
    CHECK(playemu_gms_version_code() == 0);
    CHECK(strcmp(playemu_gms_version_name(), "") == 0);
    playemu_status(buf, sizeof(buf));
    printf("  status: %s\n", buf);
    CHECK(strstr(buf, "OFF") != NULL);

    printf("== Enabled: the lie ==\n");
    playemu_enable(1);
    CHECK(playemu_is_enabled() == 1);
    CHECK(playemu_availability() == PLAYEMU_AVAIL_SUCCESS);
    CHECK(strcmp(playemu_availability_str(PLAYEMU_AVAIL_SUCCESS),
                "SUCCESS") == 0);
    CHECK(playemu_package_present(PLAYEMU_GMS_PACKAGE) == 1);
    CHECK(playemu_package_present(PLAYEMU_GSF_PACKAGE) == 1);
    CHECK(playemu_package_present("com.example.nothing") == 0);
    CHECK(playemu_package_present(NULL) == 0);
    CHECK(playemu_gms_version_code() == PLAYEMU_GMS_VERSION_CODE);
    CHECK(playemu_gms_version_code() == 242212000);
    CHECK(strcmp(playemu_gms_version_name(), "24.22.12") == 0);
    playemu_status(buf, sizeof(buf));
    printf("  status: %s\n", buf);
    CHECK(strstr(buf, "ON") != NULL);
    CHECK(strstr(buf, "24.22.12") != NULL);
    CHECK(strstr(buf, "fake, local only") != NULL);

    printf("== Stub APIs: honest about capability ==\n");
    /* Location: no fix, never fabricated coordinates. */
    rc = playemu_last_location(&loc);
    CHECK(rc == PLAYEMU_LOC_NO_FIX);
    CHECK(loc.status == PLAYEMU_LOC_NO_FIX);
    CHECK(loc.lat_microdeg == 0 && loc.lon_microdeg == 0);
    CHECK(loc.accuracy_m == 0);
    CHECK(playemu_last_location(NULL) == PLAYEMU_LOC_NO_FIX);
    /* Sign-in: no Google account exists on Rebound. */
    CHECK(playemu_sign_in_status() == PLAYEMU_AUTH_NO_ACCOUNT);
    /* Maps: client can initialise, but there are no tiles. */
    CHECK(playemu_maps_ready() == 1);
    CHECK(playemu_maps_has_tiles() == 0);
    /* Push: no token, no delivery. */
    CHECK(playemu_fcm_token(token, sizeof(token)) == PLAYEMU_FCM_NONE);
    CHECK(token[0] == 0);
    CHECK(playemu_fcm_token(NULL, 0) == PLAYEMU_FCM_NONE);
    /* Integrity: cannot be faked honestly. */
    CHECK(playemu_integrity() == PLAYEMU_INTEGRITY_UNAVAILABLE);
    /* Billing: no purchases. Ads: no fill. */
    CHECK(playemu_billing() == PLAYEMU_BILLING_UNAVAILABLE);
    CHECK(playemu_ads() == PLAYEMU_ADS_NO_FILL);

    printf("== Verdict re-judgement: PlayEmuHello (GMS-only) ==\n");
    CHECK(parse_apk("tools/playemu-hello/out/PlayEmuHello.apk", &info));
    CHECK(strcmp(info.package, "com.asher.playemuhello") == 0);
    CHECK(info.needs_play_services == 1);
    CHECK(info.abi_count == 0);
    CHECK(apk_assess(&info) == APK_VERDICT_NEEDS_PLAY_SERVICES);
    /* PlayEmu on: the GMS blocker is covered. */
    CHECK(playemu_reassess(&info) == APK_VERDICT_PLAYEMU_COVERED);
    CHECK(playemu_covers(&info) == 1);
    CHECK(strcmp(apk_verdict_str(APK_VERDICT_PLAYEMU_COVERED),
                "PLAYEMU_COVERED") == 0);
    /* PlayEmu off: back to the plain verdict. */
    playemu_enable(0);
    CHECK(playemu_reassess(&info) == APK_VERDICT_NEEDS_PLAY_SERVICES);
    CHECK(playemu_covers(&info) == 0);
    CHECK(playemu_maps_ready() == 0); /* maps client cannot init off */
    playemu_enable(1);

    printf("== Verdict re-judgement: ReboundHello (no GMS) ==\n");
    CHECK(parse_apk("tools/rebound-hello/out/ReboundHello.apk", &info));
    CHECK(info.needs_play_services == 0);
    CHECK(apk_assess(&info) == APK_VERDICT_CANDIDATE);
    CHECK(playemu_reassess(&info) == APK_VERDICT_CANDIDATE);
    CHECK(playemu_covers(&info) == 0);

    printf("== Verdict re-judgement: Luna Launcher (GMS + native) ==\n");
    CHECK(parse_apk("/home/hatch/workspace/luna-launcher/Luna-Launcher-v1.0.apk",
                    &info));
    CHECK(info.needs_play_services == 1);
    CHECK(info.abi_count == 1);
    CHECK(apk_assess(&info) == APK_VERDICT_NEEDS_PLAY_SERVICES);
    /* PlayEmu covers the GMS part, but the native .so is still a
     * blocker — PlayEmu covers GMS, not native code. */
    CHECK(playemu_reassess(&info) == APK_VERDICT_NEEDS_NATIVE_ABI);
    CHECK(playemu_covers(&info) == 0);

    printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
