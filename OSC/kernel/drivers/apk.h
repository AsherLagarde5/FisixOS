/* apk.h - Android APK inspector for Rebound OS.
 *
 * An APK is a ZIP archive. Its AndroidManifest.xml is binary XML
 * (AXML). This driver parses both, freestanding (no libc, no heap,
 * all state static), and answers the one question Rebound OS needs
 * today: is this Android 13 app a candidate for the compatibility
 * layer, and if not, exactly what blocks it?
 *
 * Android 13 = API level 33.
 *
 * Honest scope: this is inspection only. No Android app executes
 * on Rebound yet — there is no ART (Dalvik bytecode VM), no
 * Android framework, no Binder, no SurfaceFlinger (see
 * docs/ANDROID13.md for the full blocker list and roadmap).
 * apk_parse() tells you what an app IS; apk_assess() tells you
 * what would block it once the runtime exists. Nothing here
 * claims an app runs.
 *
 * Clean-room: the ZIP and AXML formats are public (APK format
 * documentation / AOSP source as reference). No Android or Google
 * proprietary code is used or copied.
 *
 * No profanity anywhere: FisixOS is the professional-vibe project.
 */
#ifndef FISIX_APK_H
#define FISIX_APK_H
#include <stdint.h>
#include <stddef.h>

#define APK_ANDROID13_API 33

#define APK_MAX_PERMISSIONS 32
#define APK_MAX_ACTIVITIES 16
#define APK_MAX_FEATURES 16
#define APK_MAX_LIBRARIES 16
#define APK_MAX_ABIS 8
#define APK_MAX_STRINGS 1024
#define APK_MAX_STRING_LEN 128
#define APK_STRING_DATA_SIZE (64u * 1024u) /* flat string storage */
#define APK_MANIFEST_MAX (256u * 1024u) /* AndroidManifest.xml cap */

#define APK_OK 0
#define APK_ERR_BAD_ZIP (-1)
#define APK_ERR_NO_MANIFEST (-2)
#define APK_ERR_BAD_MANIFEST (-3)
#define APK_ERR_TOO_BIG (-4)
#define APK_ERR_BAD_ARG (-5)
#define APK_ERR_NO_FILE (-6) /* apk_extract_file: no such entry */

typedef struct {
    char package[128];
    int32_t version_code; /* -1 = absent (some APKs omit it) */
    char version_name[32];
    int32_t min_sdk;    /* -1 = absent */
    int32_t target_sdk; /* -1 = absent */
    int perm_count;
    char permissions[APK_MAX_PERMISSIONS][96];
    int activity_count;
    char activities[APK_MAX_ACTIVITIES][128];
    uint8_t activity_launcher[APK_MAX_ACTIVITIES]; /* 1 = MAIN/LAUNCHER */
    int feature_count;
    char features[APK_MAX_FEATURES][96];
    int lib_count;
    char libraries[APK_MAX_LIBRARIES][96]; /* uses-library entries */
    int abi_count;
    char abis[APK_MAX_ABIS][16]; /* native ABIs, e.g. arm64-v8a */
    int has_dex;            /* classes.dex (or any .dex) present */
    int has_manifest;
    int needs_play_services; /* any string mentions com.google.android.gms */
} apk_info_t;

typedef enum {
    APK_VERDICT_BAD = 0, /* could not be parsed at all */
    APK_VERDICT_CANDIDATE, /* pure Java/Kotlin, no Play Services,
                              no native code: run this first */
    APK_VERDICT_NEEDS_PLAY_SERVICES,
    APK_VERDICT_NEEDS_NATIVE_ABI,
    APK_VERDICT_TOO_NEW, /* minSdk > Android 13 (API 33) */
    APK_VERDICT_NO_DEX,   /* parses, but has no code to run */
    APK_VERDICT_PLAYEMU_COVERED /* needs Play Services, and PlayEmu
                              covers it (see playemu_reassess() in
                              playemu.h). Still needs the ART/runtime
                              to actually execute — this verdict is
                              about the Play Services blocker only. */
} apk_verdict_t;

/* Parse an APK image in memory. Fills *out (zeroed first).
 * Returns APK_OK or an APK_ERR_* code. */
int apk_parse(const uint8_t *data, uint32_t len, apk_info_t *out);

/* Extract any single file from an APK by exact ZIP entry name
 * (e.g. "classes.dex") into out (cap bytes). Sets *out_len.
 * Returns APK_OK, APK_ERR_NO_FILE, or another APK_ERR_* code.
 * This is how the mini-ART gets an app's DEX out of its APK. */
int apk_extract_file(const uint8_t *data, uint32_t len, const char *name,
                     uint8_t *out, uint32_t cap, uint32_t *out_len);

/* Judge a parsed APK against Rebound's Android 13 layer. */
apk_verdict_t apk_assess(const apk_info_t *info);

/* Short label for a verdict, e.g. "CANDIDATE". */
const char *apk_verdict_str(apk_verdict_t v);

/* One-line human summary of a parsed APK into buf (NUL-terminated,
 * truncated if needed). Format:
 *   <package> v<versionName> (code <n>) minSdk <n> targetSdk <n> [dex] [native:<abis>] [gms] -> <VERDICT> */
void apk_describe(const apk_info_t *info, char *buf, uint32_t cap);

#endif
