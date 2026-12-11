/* playemu.c - PlayEmu: a fake Google Play Services for Rebound OS.
 *
 * See playemu.h for the honest scope. Summary: PlayEmu lies about
 * PRESENCE ("yea, I'm totally Google Play") and tells the truth
 * about CAPABILITY (no account, no location, no push token, no
 * attestation, no billing, no ads). It never talks to Google.
 *
 * Freestanding: no libc, no heap. Local string helpers only,
 * same pattern as apk.c.
 *
 * No profanity anywhere: FisixOS is the professional-vibe project.
 */
#include "playemu.h"

/* ---------- local helpers (no libc) ---------- */
static int p_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static uint32_t p_strlen(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static void p_strcpy_cap(char *d, const char *s, uint32_t cap)
{
    uint32_t i = 0;
    if (!cap) return;
    while (i + 1 < cap && s[i]) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static void p_strcat_cap(char *d, const char *s, uint32_t cap)
{
    uint32_t dl = p_strlen(d), i = 0;
    while (dl + i + 1 < cap && s[i]) { d[dl + i] = s[i]; i++; }
    d[dl + i] = 0;
}

static uint32_t p_itoa(int32_t v, char *buf)
{
    char tmp[16];
    uint32_t n = 0, i = 0;
    int neg = 0;
    if (v < 0) { neg = 1; v = -v; }
    if (v == 0) tmp[n++] = '0';
    while (v > 0) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    if (neg) buf[i++] = '-';
    while (n > 0) buf[i++] = tmp[--n];
    buf[i] = 0;
    return i;
}

/* ---------- state ---------- */
#ifdef FISIX_MOBILE
static int g_playemu_on = 1; /* Rebound OS: lie by default */
#else
static int g_playemu_on = 0; /* plain FisixOS: off by default */
#endif

void playemu_enable(int on)
{
    g_playemu_on = on ? 1 : 0;
}

int playemu_is_enabled(void)
{
    return g_playemu_on;
}

int playemu_availability(void)
{
    return g_playemu_on ? PLAYEMU_AVAIL_SUCCESS
                        : PLAYEMU_AVAIL_SERVICE_MISSING;
}

const char *playemu_availability_str(int code)
{
    switch (code) {
    case PLAYEMU_AVAIL_SUCCESS: return "SUCCESS";
    case PLAYEMU_AVAIL_SERVICE_MISSING: return "SERVICE_MISSING";
    case PLAYEMU_AVAIL_SERVICE_VERSION_UPDATE_REQUIRED:
        return "SERVICE_VERSION_UPDATE_REQUIRED";
    case PLAYEMU_AVAIL_SERVICE_DISABLED: return "SERVICE_DISABLED";
    default: return "UNKNOWN";
    }
}

int playemu_package_present(const char *package)
{
    if (!g_playemu_on || !package) return 0;
    return p_strcmp(package, PLAYEMU_GMS_PACKAGE) == 0 ||
           p_strcmp(package, PLAYEMU_GSF_PACKAGE) == 0;
}

int32_t playemu_gms_version_code(void)
{
    return g_playemu_on ? PLAYEMU_GMS_VERSION_CODE : 0;
}

const char *playemu_gms_version_name(void)
{
    return g_playemu_on ? PLAYEMU_GMS_VERSION_NAME : "";
}

int playemu_last_location(playemu_location_t *out)
{
    /* No location provider on Rebound, and PlayEmu will not invent
     * coordinates. An app gets "no fix" and must cope — the same
     * answer a real device gives with location off. */
    if (!out) return PLAYEMU_LOC_NO_FIX;
    out->status = PLAYEMU_LOC_NO_FIX;
    out->lat_microdeg = 0;
    out->lon_microdeg = 0;
    out->accuracy_m = 0;
    return PLAYEMU_LOC_NO_FIX;
}

int playemu_sign_in_status(void)
{
    /* No Google account exists on Rebound. Sign-in is declined,
     * offline, with no account created and no credentials stored. */
    return PLAYEMU_AUTH_NO_ACCOUNT;
}

int playemu_maps_ready(void)
{
    /* The Maps client library can initialise against PlayEmu —
     * that is the lie. It will find no tiles (see below). */
    return g_playemu_on ? 1 : 0;
}

int playemu_maps_has_tiles(void)
{
    /* Map tiles come from Google's servers. PlayEmu never talks
     * to Google, so there are no tiles, ever. */
    return 0;
}

int playemu_fcm_token(char *buf, uint32_t cap)
{
    /* No Firebase Cloud Messaging: no registration token, no push
     * delivery. An app asking for a token gets an empty answer. */
    if (buf && cap) buf[0] = 0;
    return PLAYEMU_FCM_NONE;
}

int playemu_integrity(void)
{
    /* Play Integrity / SafetyNet attestation is a verdict signed
     * by Google about this device. A local shim cannot produce
     * one, and faking a signed verdict would be fraud, not a
     * compatibility lie. Apps that require attestation fail here,
     * honestly. */
    return PLAYEMU_INTEGRITY_UNAVAILABLE;
}

int playemu_billing(void)
{
    /* No Google Play Billing: no products, no purchases. */
    return PLAYEMU_BILLING_UNAVAILABLE;
}

int playemu_ads(void)
{
    /* No AdMob: no ad is ever filled. */
    return PLAYEMU_ADS_NO_FILL;
}

apk_verdict_t playemu_reassess(const apk_info_t *info)
{
    if (!info || !info->has_manifest) return APK_VERDICT_BAD;
    if (!g_playemu_on) return apk_assess(info);
    if (info->min_sdk > APK_ANDROID13_API) return APK_VERDICT_TOO_NEW;
    if (info->needs_play_services) {
        /* PlayEmu covers the GMS blocker — but only the GMS
         * blocker. Native code still needs the native runtime,
         * and an app with no dex still has no code to run. */
        if (info->abi_count > 0) return APK_VERDICT_NEEDS_NATIVE_ABI;
        if (!info->has_dex) return APK_VERDICT_NO_DEX;
        return APK_VERDICT_PLAYEMU_COVERED;
    }
    return apk_assess(info);
}

int playemu_covers(const apk_info_t *info)
{
    return playemu_reassess(info) == APK_VERDICT_PLAYEMU_COVERED;
}

void playemu_status(char *buf, uint32_t cap)
{
    char num[16];
    if (!buf || !cap) return;
    buf[0] = 0;
    if (g_playemu_on) {
        p_strcpy_cap(buf, "PlayEmu ON: Google Play Services ", cap);
        p_strcat_cap(buf, PLAYEMU_GMS_VERSION_NAME, cap);
        p_strcat_cap(buf, " (code ", cap);
        p_itoa(PLAYEMU_GMS_VERSION_CODE, num);
        p_strcat_cap(buf, num, cap);
        p_strcat_cap(buf, ") fake, local only", cap);
    } else {
        p_strcpy_cap(buf, "PlayEmu OFF: apps see no Play Services", cap);
    }
}
