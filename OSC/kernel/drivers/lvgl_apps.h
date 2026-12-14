/* FisixOS LVGL app screens.
 *
 * 2026-12-14 (Asher: remove any app not from the original
 * sources): the Browsy/ReTerm/Pathify/Nano lookalike screens
 * and the XCalc reimplementation tile were removed. The
 * original codebases remain in OSC/builtin-tools/ and were
 * not deleted. Remaining screens: CliPong launcher (Rust
 * port of the original source) and NTFS (native core).
 * Native FisixOS apps live in gui.c.
 */
#ifndef FISIX_LVGL_APPS_H
#define FISIX_LVGL_APPS_H

/* Show the LVGL screen for an app. Returns 1 if this module owns
 * the app (screen shown), 0 if the tile should fall through to the
 * old gui.c path. */
int lvgl_apps_show(const char *app);
/* Return to the Start screen from an app screen. */
void lvgl_apps_back(void);

#endif
