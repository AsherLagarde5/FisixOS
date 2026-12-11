/* playemu.h - PlayEmu: a fake Google Play Services for Rebound OS.
 *
 * What it is: a clean-room shim that lies to Android apps and says
 * "yea, I'm totally Google Play". When an app asks "is Google Play
 * Services here?", PlayEmu answers yes. When an app asks Play
 * Services to DO something real, PlayEmu answers honestly about
 * what it can and cannot do — it never fabricates a Google account,
 * a location, a push token, or an attestation verdict.
 *
 * What it is NOT:
 * - Not Google's code. No Play Services APK, library, or asset is
 *   used or copied. Every string and behaviour here is written
 *   from the public Android API documentation.
 * - Not a connection to Google. PlayEmu never talks to any Google
 *   server, and never pretends to be Play Services to one. It is
 *   a LOCAL shim: it answers the app, on the device, and goes no
 *   further. An app that needs a real Google backend (account
 *   sign-in, FCM push, Play Integrity attestation, paid billing)
 *   will still fail — PlayEmu says so instead of faking it.
 * - Not a runtime. There is still no ART, no Android framework,
 *   no Binder (docs/ANDROID13.md). PlayEmu is the lie layer; the
 *   runtime that would let an app actually execute is the next
 *   stage. A verdict of PLAYEMU_COVERED means "the Play Services
 *   blocker is covered by the lie", not "this app runs".
 *
 * Enabled by default on Rebound OS (--mobile builds, FISIX_MOBILE),
 * off by default on plain FisixOS. Toggle at runtime with the
 * `playemu` terminal command (on / off / status).
 *
 * Freestanding: no libc, no heap, all state static — same pattern
 * as apk.c / deb.c.
 *
 * No profanity anywhere: FisixOS is the professional-vibe project.
 */
#ifndef FISIX_PLAYEMU_H
#define FISIX_PLAYEMU_H
#include <stdint.h>
#include <stddef.h>
#include "apk.h"

/* The packages PlayEmu pretends to be. These are the real package
 * names apps look up (com.google.android.gms = Play Services,
 * com.google.android.gsf = Google Services Framework) — naming
 * them is the lie itself, and it is the whole point of this shim. */
#define PLAYEMU_GMS_PACKAGE "com.google.android.gms"
#define PLAYEMU_GSF_PACKAGE "com.google.android.gsf"
/* The version PlayEmu claims to be. A plausible current GMS
 * version (24.22.x era). This is a claimed version, not an
 * installed one — PlayEmu is not Google Play Services. */
#define PLAYEMU_GMS_VERSION_CODE 242212000
#define PLAYEMU_GMS_VERSION_NAME "24.22.12"

/* GoogleApiAvailability result codes (real Android constants,
 * from the public API docs). SUCCESS = 0 is the answer apps
 * want to hear; SERVICE_MISSING = 1 is what they hear when
 * PlayEmu is off. */
#define PLAYEMU_AVAIL_SUCCESS 0
#define PLAYEMU_AVAIL_SERVICE_MISSING 1
#define PLAYEMU_AVAIL_SERVICE_VERSION_UPDATE_REQUIRED 2
#define PLAYEMU_AVAIL_SERVICE_DISABLED 3

/* Location: PlayEmu never fabricates a position. */
#define PLAYEMU_LOC_OK 0     /* a real fix exists (never on Rebound) */
#define PLAYEMU_LOC_NO_FIX 1 /* no fix — last location unknown */
/* Sign-in: PlayEmu never fabricates a Google account. */
#define PLAYEMU_AUTH_SIGNED_IN 0 /* a real Google account (never) */
#define PLAYEMU_AUTH_NO_ACCOUNT 1
#define PLAYEMU_AUTH_OFFLINE 2
/* Maps: the client can initialise, but there are no tiles. */
#define PLAYEMU_MAPS_OK 0       /* map tiles available (never) */
#define PLAYEMU_MAPS_NO_TILES 1 /* client up, no tiles, no Google */
/* Push (FCM): no token, no delivery. */
#define PLAYEMU_FCM_NONE 0
/* Play Integrity / SafetyNet: cannot be faked honestly. */
#define PLAYEMU_INTEGRITY_OK 0          /* attested (never) */
#define PLAYEMU_INTEGRITY_UNAVAILABLE 1 /* no attestation possible */
/* Billing: no purchases. */
#define PLAYEMU_BILLING_OK 0
#define PLAYEMU_BILLING_UNAVAILABLE 3 /* BillingResponseCode.BILLING_UNAVAILABLE */
/* Ads: no fill. */
#define PLAYEMU_ADS_FILL 0
#define PLAYEMU_ADS_NO_FILL 1

typedef struct {
    int status; /* PLAYEMU_LOC_OK or PLAYEMU_LOC_NO_FIX */
    int32_t lat_microdeg; /* 0 unless status is OK */
    int32_t lon_microdeg; /* 0 unless status is OK */
    uint32_t accuracy_m;  /* 0 unless status is OK */
} playemu_location_t;

/* Enable / disable PlayEmu at runtime. Default: on under
 * --mobile (FISIX_MOBILE), off otherwise. */
void playemu_enable(int on);
int playemu_is_enabled(void);

/* GoogleApiAvailability.isGooglePlayServicesAvailable() equivalent:
 * SUCCESS (0) when PlayEmu is on, SERVICE_MISSING (1) when off. */
int playemu_availability(void);
const char *playemu_availability_str(int code);

/* PackageManager-style presence check: 1 if PlayEmu is on and the
 * package is one PlayEmu pretends to be (gms or gsf), else 0. */
int playemu_package_present(const char *package);
/* Claimed GMS version. 0 when PlayEmu is off (it does not lie
 * while it is off). The name pointer is a static string. */
int32_t playemu_gms_version_code(void);
const char *playemu_gms_version_name(void);

/* Stub client APIs. Each returns the documented code above.
 * None of them contacts any server. */
int playemu_last_location(playemu_location_t *out);
int playemu_sign_in_status(void);
int playemu_maps_ready(void);     /* 1 = Maps client can initialise */
int playemu_maps_has_tiles(void); /* 0 = no tiles, ever */
int playemu_fcm_token(char *buf, uint32_t cap); /* 0 = no token */
int playemu_integrity(void);
int playemu_billing(void);
int playemu_ads(void);

/* Re-judge a parsed APK with PlayEmu in the picture. Same rules
 * as apk_assess(), except an app whose ONLY blocker is Play
 * Services (no native code, has dex, minSdk <= 33) becomes
 * APK_VERDICT_PLAYEMU_COVERED when PlayEmu is on. Native code is
 * still a blocker: PlayEmu covers GMS, not .so files. When
 * PlayEmu is off, this is identical to apk_assess(). */
apk_verdict_t playemu_reassess(const apk_info_t *info);

/* 1 if playemu_reassess() says PLAYEMU_COVERED for this APK. */
int playemu_covers(const apk_info_t *info);

/* One-line status into buf, e.g.
 * "PlayEmu ON: Google Play Services 24.22.12 (fake, local only)"
 * or "PlayEmu OFF: apps see no Play Services". */
void playemu_status(char *buf, uint32_t cap);

#endif
