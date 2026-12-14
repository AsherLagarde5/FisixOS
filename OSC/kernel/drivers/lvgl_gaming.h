#ifndef FISIX_LVGL_GAMING_H
#define FISIX_LVGL_GAMING_H

#include <stdint.h>
#include "amd_zseries.h"

/* Gaming mode LVGL overlay (2026-12-14): full-screen,
 * gamepad-first launcher drawn over the desktop shell.
 * Exiting deletes only the overlay, so the desktop (and its
 * clock timer) is untouched underneath. Launching a tile
 * uses the existing app path; closing the app resumes LVGL
 * with the overlay still up, i.e. back in Gaming mode.
 * Touch works through the normal LVGL pointer indev.
 * State/navigation live in gaming_mode.c (host-tested). */

/* Show the overlay. chip is AMD_Z_NONE for manual entry on
   non-Z hardware; the header then says so honestly. */
void lvgl_gaming_show(amd_zseries_chip_t chip);
/* Manual entry (desktop tile / terminal command): reuses
   the chip seen at boot, AMD_Z_NONE if there was none. */
void lvgl_gaming_enter_manual(void);
void lvgl_gaming_hide(void);
int lvgl_gaming_is_active(void);

/* Feed one gamepad sample (buttons bit0=A, bit1=B; hat
   0..7/-1; stick percent -100..100). No-op when inactive. */
void lvgl_gaming_gamepad(uint32_t buttons, int hat,
                         int stick_x, int stick_y);

#endif
