/* Gaming mode overlay — see lvgl_gaming.h and gaming_mode.h.
 * Layout is in LVGL logical coordinates (1280x720 while Super
 * Scaling is on, scaled to the native GOP mode in the flush),
 * so tiles stay large and readable at 1920x1080 and
 * 1920x1200 handheld panels without per-resolution code. */
#include "lvgl_gaming.h"
#include "gaming_mode.h"
#include "lvgl_port.h"
#include "lvgl_apps.h"
#include "gui.h"
#ifdef FISIX_LBAE
#include "lbae.h"
#endif

#include "lvgl.h"

static lv_obj_t *gaming_overlay = 0;
static lv_obj_t *gaming_tile_objs[GAMING_TILE_COUNT];
static gaming_state_t gaming_st;
static amd_zseries_chip_t gaming_last_chip = AMD_Z_NONE;

static void gaming_refresh_selection(void)
{
    int i;
    for (i = 0; i < GAMING_TILE_COUNT; i++) {
        if (!gaming_tile_objs[i]) continue;
        if (i == gaming_st.selected) {
            lv_obj_set_style_border_width(gaming_tile_objs[i], 4, 0);
            lv_obj_set_style_border_color(gaming_tile_objs[i],
                                          lv_color_hex(0xFFFFFF), 0);
        } else {
            lv_obj_set_style_border_width(gaming_tile_objs[i], 0, 0);
        }
    }
}

static void gaming_do_action(gaming_action_t action)
{
    const gaming_tile_t *tile;
    if (action == GAMING_ACTION_EXIT) {
        lvgl_gaming_hide();
#ifdef FISIX_LBAE
        /* Gaming mode is the handheld entry point; exiting it
           enters the desktop session. With LBAE built in that
           is the LBAE session (KDE Plasma default, LVGL
           fallback with the blocker logged); without LBAE the
           normal LVGL desktop underneath is simply revealed. */
        lbae_enter_desktop_session("gaming-exit");
#endif
        return;
    }
    if (action != GAMING_ACTION_LAUNCH) {
        gaming_refresh_selection();
        return;
    }
    tile = &gaming_tiles()[gaming_st.selected];
    /* Same launch path as the desktop shell: LVGL app screen
       first, else suspend LVGL and open the old-GUI app. The
       overlay stays in place, so closing the app returns to
       Gaming mode. */
    if (lvgl_apps_show(tile->app)) return;
    lvgl_port_suspend();
    gui_open_app_public(tile->app);
}

static void gaming_tile_event(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    gaming_do_action(gaming_activate_tile(&gaming_st, index));
}

void lvgl_gaming_show(amd_zseries_chip_t chip)
{
    lv_obj_t *scr, *lbl, *grid;
    const amd_zseries_profile_t *prof;
    char header[96];
    int i, pos;
    int32_t sw, sh;

    if (gaming_overlay) {
        gaming_last_chip = chip;
        gaming_enter(&gaming_st, chip);
        gaming_refresh_selection();
        lv_obj_clear_flag(gaming_overlay, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(lv_screen_active());
        return;
    }
    gaming_last_chip = chip;
    gaming_enter(&gaming_st, chip);
    prof = amd_zseries_profile(chip);
    scr = lv_screen_active();
    sw = lv_display_get_horizontal_resolution(0);
    sh = lv_display_get_vertical_resolution(0);

    gaming_overlay = lv_obj_create(scr);
    lv_obj_set_size(gaming_overlay, sw, sh);
    lv_obj_set_pos(gaming_overlay, 0, 0);
    lv_obj_set_style_bg_color(gaming_overlay, lv_color_hex(0x101418), 0);
    lv_obj_set_style_bg_opa(gaming_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(gaming_overlay, 0, 0);
    lv_obj_set_style_border_width(gaming_overlay, 0, 0);
    lv_obj_set_style_pad_all(gaming_overlay, 32, 0);
    lv_obj_clear_flag(gaming_overlay, LV_OBJ_FLAG_SCROLLABLE);

    lbl = lv_label_create(gaming_overlay);
    lv_label_set_text(lbl, "GAMING MODE");
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    /* Chip + profile line, built by hand (no snprintf).
       Manual entry on non-Z hardware says so; TDP is the
       published class label only, FisixOS does not set TDP. */
    pos = 0;
    {
        const char *parts[8];
        int pi;
        char cores[4], cus[4], tdp[8];
        cores[0] = (char)('0' + (prof->cores % 10));
        cores[1] = 0;
        cus[0] = prof->gpu_cus >= 10 ? (char)('0' + prof->gpu_cus / 10) : 0;
        cus[1] = (char)('0' + (prof->gpu_cus % 10));
        cus[2] = 0;
        if (prof->gpu_cus < 10) { cus[0] = cus[1]; cus[1] = 0; }
        tdp[0] = (char)('0' + (prof->tdp_min_w % 10));
        tdp[1] = '-';
        tdp[2] = prof->tdp_max_w >= 10
                     ? (char)('0' + prof->tdp_max_w / 10) : '0';
        tdp[3] = (char)('0' + (prof->tdp_max_w % 10));
        tdp[4] = 'W';
        tdp[5] = 0;
        if (chip == AMD_Z_NONE) {
            parts[0] = "Manual entry (no Z-series chip detected)";
            parts[1] = 0;
        } else {
            parts[0] = prof->name;
            parts[1] = "  -  ";
            parts[2] = prof->zen;
            parts[3] = ", ";
            parts[4] = cores;
            parts[5] = " cores, ";
            parts[6] = prof->rdna;
            parts[7] = 0;
        }
        for (pi = 0; parts[pi]; pi++) {
            const char *p = parts[pi];
            while (*p && pos < 90) header[pos++] = *p++;
        }
        if (chip != AMD_Z_NONE) {
            const char *tail[5];
            tail[0] = " ";
            tail[1] = cus;
            tail[2] = " CU, ";
            tail[3] = tdp;
            tail[4] = " class";
            for (pi = 0; pi < 5; pi++) {
                const char *p = tail[pi];
                while (*p && pos < 94) header[pos++] = *p++;
            }
        }
        header[pos] = 0;
    }
    lbl = lv_label_create(gaming_overlay);
    lv_label_set_text(lbl, header);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xB0B0B0), 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 0, 40);

    grid = lv_obj_create(gaming_overlay);
    lv_obj_set_size(grid, sw - 64, sh - 180);
    lv_obj_align(grid, LV_ALIGN_TOP_LEFT, 0, 80);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_set_style_pad_all(grid, 0, 0);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_gap(grid, 20, 0);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLLABLE);

    for (i = 0; i < GAMING_TILE_COUNT; i++) {
        const gaming_tile_t *tile = &gaming_tiles()[i];
        lv_obj_t *btn = lv_button_create(grid);
        lv_obj_t *tlbl;
        /* Large tiles: a quarter of the logical width each,
           so touch targets stay big on a 7-inch panel. */
        lv_obj_set_size(btn, (sw - 64 - 60) / GAMING_COLUMNS, 150);
        lv_obj_set_style_bg_color(btn, lv_color_hex(tile->color), 0);
        lv_obj_set_style_radius(btn, 20, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_add_event_cb(btn, gaming_tile_event,
                            LV_EVENT_CLICKED, (void *)(intptr_t)i);
        tlbl = lv_label_create(btn);
        lv_label_set_text(tlbl, tile->display);
        lv_obj_set_style_text_font(tlbl, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(tlbl, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(tlbl);
        gaming_tile_objs[i] = btn;
    }

    lbl = lv_label_create(gaming_overlay);
    lv_label_set_text(lbl,
        "D-pad / stick: move   A: open   B: desktop   Touch works too");
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xB0B0B0), 0);
    lv_obj_align(lbl, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    gaming_refresh_selection();
    lv_obj_invalidate(lv_screen_active());
}

void lvgl_gaming_enter_manual(void)
{
    lvgl_gaming_show(gaming_last_chip);
}

void lvgl_gaming_hide(void)
{
    gaming_exit(&gaming_st);
    if (gaming_overlay) {
        lv_obj_delete(gaming_overlay);
        gaming_overlay = 0;
        {
            int i;
            for (i = 0; i < GAMING_TILE_COUNT; i++)
                gaming_tile_objs[i] = 0;
        }
    }
    lv_obj_invalidate(lv_screen_active());
}

int lvgl_gaming_is_active(void)
{
    return gaming_st.active && gaming_overlay != 0;
}

void lvgl_gaming_gamepad(uint32_t buttons, int hat,
                         int stick_x, int stick_y)
{
    if (!lvgl_gaming_is_active()) return;
    gaming_do_action(gaming_gamepad(&gaming_st, buttons, hat,
                                    stick_x, stick_y));
}
