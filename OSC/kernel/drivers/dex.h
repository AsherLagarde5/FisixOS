/* dex.h - mini-ART: a minimal Dalvik interpreter for Rebound OS.
 *
 * What it is: the smallest Dalvik bytecode interpreter that can
 * run a real, simple Android 13 app. It parses DEX 035, finds the
 * LAUNCHER activity, runs its <init> then onCreate(Bundle), and
 * returns the content view's text. The first Android app code
 * ever executed on Rebound's stack.
 *
 * What it is NOT: ART. It implements exactly the opcodes the
 * two test apps use (ReboundHello, PlayEmuHello), plus framework
 * stubs for Activity, TextView, and Bundle. It has one DEX file
 * per APK (no multidex), no fields, no arrays, no exceptions, no
 * garbage collection (objects live in a small static pool), no
 * layouts (only a programmatic TextView), and it does not render
 * the Android view into the LVGL GUI — the caller gets the text
 * back and decides what to do with it. Anything outside the
 * subset fails with DEX_ERR_UNSUPPORTED_OPCODE or
 * DEX_ERR_UNSUPPORTED_METHOD, and the offending opcode/method is
 * reported, so the next thing to implement is always known.
 *
 * Freestanding: no libc, no heap, all state static — same
 * pattern as apk.c / playemu.c.
 *
 * No profanity anywhere: FisixOS is the professional-vibe project.
 */
#ifndef FISIX_DEX_H
#define FISIX_DEX_H
#include <stdint.h>
#include <stddef.h>

#define DEX_OK 0
#define DEX_ERR_BAD_DEX (-1)         /* bad magic / truncated header */
#define DEX_ERR_NO_CLASS (-2)        /* activity class not in the DEX */
#define DEX_ERR_NO_METHOD (-3)       /* onCreate not found */
#define DEX_ERR_UNSUPPORTED_OPCODE (-4)
#define DEX_ERR_UNSUPPORTED_METHOD (-5)
#define DEX_ERR_NO_MEMORY (-6)       /* object pool full */
#define DEX_ERR_BAD_ARG (-7)
#define DEX_ERR_NO_CONTENT_VIEW (-8) /* onCreate set no content view */
#define DEX_ERR_TOO_BIG (-9)         /* DEX larger than the cap */

/* DEX images larger than this are refused (the test apps are
 * ~1 KB; a real app's classes.dex is megabytes and the mini-ART
 * is not the tool for it). */
#define DEX_MAX_SIZE (256u * 1024u)

/* Run the LAUNCHER activity of a DEX image.
 *   dex          - classes.dex bytes
 *   dex_len      - length of the DEX image
 *   activity_dotted - e.g. "com.asher.reboundhello.MainActivity"
 *   text_out     - receives the content TextView's text (NUL-term)
 *   text_cap     - capacity of text_out
 * Returns DEX_OK or a DEX_ERR_* code. On success, text_out holds
 * exactly what the app put on screen (e.g. "Hello from Rebound OS").
 * On failure, text_out is set to "" and dex_last_error() names the
 * problem. */
int dex_run_activity(const uint8_t *dex, uint32_t dex_len,
                     const char *activity_dotted,
                     char *text_out, uint32_t text_cap);

/* Boot self-test: runs every embedded APK's LAUNCHER activity in
 * the mini-ART and reports the on-screen text through print()
 * (kernel debug_print on serial). A failure is reported, not
 * fatal. When no APK is embedded, prints SKIP. */
void dex_selftest(void (*print)(const char *));

/* Human-readable detail for the last failure, e.g.
 * "unsupported opcode 0x1a" or "unsupported method
 * android/widget/Button;.setText". Empty string when the last
 * run succeeded. */
const char *dex_last_error(void);

/* The offending opcode byte of the last UNSUPPORTED_OPCODE
 * failure, or 0. */
uint8_t dex_last_opcode(void);

#endif
