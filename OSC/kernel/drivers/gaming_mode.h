#ifndef GAMING_MODE_H
#define GAMING_MODE_H

#include <stdint.h>
#include "amd_zseries.h"

/* Gaming mode core (2026-12-14): the gamepad-first launcher
 * state, kept free of LVGL and hardware so the host test can
 * drive navigation, A/B handling and the auto-enter decision
 * directly. lvgl_gaming.c renders this state; kernel.c feeds
 * it gamepad, touch and keyboard events.
 *
 * Rules:
 *  - Z-series detection auto-enters Gaming mode at boot.
 *  - Any machine can enter manually (desktop tile / terminal
 *    command) so it is testable in QEMU on non-Z hardware.
 *  - B (or the Desktop tile) exits to the normal desktop.
 *  - A launches the selected tile through the existing app
 *    path; closing that app returns to Gaming mode.
 * No frame-rate or GPU-acceleration claims: display is the
 * UEFI GOP framebuffer, rendering is LVGL software. */

#define GAMING_TILE_COUNT 8
#define GAMING_COLUMNS 4

typedef struct {
    const char *display;  /* tile label */
    const char *app;      /* gui_open_app_public() name, or
                             "DESKTOP" for the exit tile */
    uint32_t color;
} gaming_tile_t;

typedef enum {
    GAMING_ACTION_NONE = 0,
    GAMING_ACTION_LAUNCH,  /* launch tiles[selected].app */
    GAMING_ACTION_EXIT     /* leave Gaming mode for the desktop */
} gaming_action_t;

typedef struct {
    int active;
    int selected;               /* index into gaming_tiles() */
    amd_zseries_chip_t chip;    /* AMD_Z_NONE on manual entry */
    uint32_t prev_buttons;      /* edge detection for A/B */
    int prev_hat;               /* edge detection for D-pad */
    int stick_latched_x;        /* stick must recentre to repeat */
    int stick_latched_y;
} gaming_state_t;

const gaming_tile_t *gaming_tiles(void);

/* Enter Gaming mode. chip may be AMD_Z_NONE (manual entry). */
void gaming_enter(gaming_state_t *st, amd_zseries_chip_t chip);
void gaming_exit(gaming_state_t *st);

/* Boot decision: 1 when this chip should auto-enter. */
int gaming_should_auto_enter(amd_zseries_chip_t chip);

/* Move selection by dx/dy tiles, clamped to the grid (no
   wrap: a handheld D-pad should stop at the edge). */
void gaming_move(gaming_state_t *st, int dx, int dy);

/* Feed one gamepad sample. buttons bit0 = A (button 1),
   bit1 = B (button 2) by the usual HID button order; hat is
   0..7 clockwise from up or -1 centred; stick_x/stick_y are
   -100..100 percent. Actions fire on press edges only, so
   holding A does not relaunch. */
gaming_action_t gaming_gamepad(gaming_state_t *st, uint32_t buttons,
                               int hat, int stick_x, int stick_y);

/* Keyboard fallback (QEMU testing without a pad): arrows move,
   Enter = A, Esc = B. key is a gaming_key_t value. */
typedef enum {
    GAMING_KEY_NONE = 0,
    GAMING_KEY_UP, GAMING_KEY_DOWN, GAMING_KEY_LEFT, GAMING_KEY_RIGHT,
    GAMING_KEY_ENTER, GAMING_KEY_ESC
} gaming_key_t;
gaming_action_t gaming_key(gaming_state_t *st, gaming_key_t key);

/* Touch / mouse: select tile index and activate it. */
gaming_action_t gaming_activate_tile(gaming_state_t *st, int index);

#endif
