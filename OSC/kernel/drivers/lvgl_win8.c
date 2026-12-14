/* FisixOS GNOME-style shell, built on LVGL — see lvgl_win8.h.
 *
 * The file is still called lvgl_win8.c (and the API is still
 * lvgl_win8_init/show/resume) so kernel.c and the Makefile do not
 * need to change; only the look changed, from the old Windows 8
 * Start screen to a GNOME-style desktop.
 *
 * Layout (logical 1280x720 while Super Scaling is on; the flush
 * scales it to the native GOP resolution, up to 32K):
 *  - Top bar (40px, dark): "Activities" pill on the left, live
 *    clock/date in the centre (CMOS RTC, updated once a minute),
 *    "FISIXOS" status text on the right.
 *  - Dock (76px, dark, left): rounded app icons for the pinned
 *    apps, plus a "Show Apps" button at the bottom.
 *  - App grid: GNOME-style rounded cards (radius 20) with a
 *    coloured rounded icon tile and the app name underneath.
 *    Page 0 is the main grid, page 1 ("All Apps") holds the rest.
 *    Activities toggles between the two pages.
 *  - Toast: rounded, dark, bottom-centre, "OPENING <name>".
 *
 * 60fps note: the old Win8 live bar animation is gone — it forced
 * a redraw every frame. The shell is now flat colours, small
 * shadows (width 4) and one 1-second clock timer that only
 * rewrites its label when the minute changes, so the framebuffer
 * is mostly idle. That keeps the door open for 60fps where the
 * hardware allows it; it does NOT prove 4K 60fps, which has not
 * been measured on real hardware.
 *
 * Wired vs stubbed (honest):
 *  - WIRED: an app press shows a toast and calls
 *    gui_open_app_public(name), the existing FisixOS app path
 *    (Terminal/Files/Nano/Calculator/Games/Pong/Minesweeper/Snake
 *    and the .fse apps Browsy/ReTerm/Nano/Pathify/Clipong/Z).
 *    Opening an app suspends LVGL; closing the old-GUI window
 *    (X button or Esc) resumes the shell. The clock reads the
 *    real CMOS RTC; if the RTC cannot be read it shows "FISIXOS".
 *  - STUBBED: Shutdown only opens the generic old-GUI window for
 *    the name (there is no ACPI S5 call from an icon yet); there
 *    is no search box (GNOME has one, this shell does not yet);
 *    no workspaces, no user picture, no second-monitor support.
 */
#include "lvgl_win8.h"
#include "lvgl_port.h"
#include "lvgl_apps.h"
#include "icons_generated.h"
#include "generic.h"
#include "gui.h"
#include "lvgl_gaming.h"

#include "lvgl.h"

/* GNOME (Adwaita dark) palette. */
#define GNOME_BG        0x242424
#define GNOME_TOPBAR    0x1A1A1A
#define GNOME_DOCK      0x2E2E2E
#define GNOME_CARD      0x303030
#define GNOME_BTN       0x3D3D3D
#define GNOME_TEXT      0xFFFFFF
#define GNOME_MUTED     0xB0B0B0
#define GNOME_TOP_H     40
#define GNOME_DOCK_W    76
#define GNOME_RADIUS    20
#define GNOME_ICON_R    16

static lv_obj_t *gnome_toast = 0;
static lv_obj_t *gnome_tv = 0;
static lv_obj_t *gnome_clock = 0;
static int gnome_page = 0;
static char gnome_clock_buf[40];
static int gnome_clock_len = -1;

static void gnome_toast_hide(lv_timer_t *t)
{
    (void)t;
    if (gnome_toast) lv_obj_add_flag(gnome_toast, LV_OBJ_FLAG_HIDDEN);
}

static void gnome_toast_show(const char *name)
{
    char buf[64];
    int i = 0;
    if (!gnome_toast) return;
    /* "OPENING <name>" — no libc snprintf in the kernel. */
    const char *p = "OPENING ";
    while (*p && i < 60) buf[i++] = *p++;
    p = name;
    while (*p && i < 60) buf[i++] = *p++;
    buf[i] = 0;
    lv_label_set_text(gnome_toast, buf);
    lv_obj_clear_flag(gnome_toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_create(gnome_toast_hide, 2000, 0);
}

/* Live clock: "HH:MM  D Mon YYYY", from the CMOS RTC. Runs once a
 * second but only rewrites the label when the text changed, so it
 * costs almost no redraws. */
static void gnome_clock_update(lv_timer_t *t)
{
    static const char *months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    rtc_time_t rt;
    char buf[40];
    int i = 0, j;
    (void)t;
    if (!gnome_clock) return;
    if (!generic_rtc_read(&rt)) {
        lv_label_set_text(gnome_clock, "FISIXOS");
        return;
    }
    /* HH:MM — two digits each, built by hand. */
    buf[i++] = (char)('0' + rt.hour / 10);
    buf[i++] = (char)('0' + rt.hour % 10);
    buf[i++] = ':';
    buf[i++] = (char)('0' + rt.minute / 10);
    buf[i++] = (char)('0' + rt.minute % 10);
    buf[i++] = ' ';
    buf[i++] = ' ';
    /* Day, no leading zero. */
    if (rt.day >= 10) buf[i++] = (char)('0' + rt.day / 10);
    buf[i++] = (char)('0' + rt.day % 10);
    buf[i++] = ' ';
    if (rt.month >= 1 && rt.month <= 12) {
        const char *m = months[rt.month - 1];
        while (*m) buf[i++] = *m++;
    }
    buf[i++] = ' ';
    /* Year, four digits. */
    buf[i++] = (char)('0' + (rt.year / 1000) % 10);
    buf[i++] = (char)('0' + (rt.year / 100) % 10);
    buf[i++] = (char)('0' + (rt.year / 10) % 10);
    buf[i++] = (char)('0' + rt.year % 10);
    buf[i] = 0;
    /* Only touch the label when it actually changed. */
    for (j = 0; j <= i; j++) {
        if (gnome_clock_buf[j] != buf[j]) break;
    }
    if (j <= i) {
        for (j = 0; j <= i; j++) gnome_clock_buf[j] = buf[j];
        gnome_clock_len = i;
        lv_label_set_text(gnome_clock, gnome_clock_buf);
    }
    (void)gnome_clock_len;
}

static void gnome_activities_event(lv_event_t *e)
{
    (void)e;
    if (!gnome_tv) return;
    gnome_page = gnome_page ? 0 : 1;
    lv_tileview_set_tile_by_index(gnome_tv, (uint32_t)gnome_page, 0, LV_ANIM_OFF);
}

static void gnome_app_event(lv_event_t *e)
{
    const char *name = (const char *)lv_event_get_user_data(e);
    if (!name) return;
    /* Gaming tile: manual Gaming-mode entry, available on
       any hardware so it can be tested in QEMU. Z-series
       handhelds enter automatically at boot instead. */
    if (name[0] == 'G' && name[1] == 'A' && name[2] == 'M' &&
        name[3] == 'I') {
        lvgl_gaming_enter_manual();
        return;
    }
    gnome_toast_show(name);
    /* LVGL app screen first (Browsy/ReTerm/Pathify/Z/Nano/Clipong):
     * it owns the screen and returns 1. Otherwise hand the app to
     * the existing FisixOS GUI and stop LVGL drawing. */
    if (lvgl_apps_show(name)) return;
    lvgl_port_suspend();
    gui_open_app_public(name);
}

/* One GNOME app-grid card: a dark rounded card holding a coloured
 * rounded icon tile (the app's white glyph on its accent colour)
 * with the app name underneath. */
static lv_obj_t *gnome_add_app(lv_obj_t *parent, const char *display, const char *app,
                               uint32_t color)
{
    lv_obj_t *btn, *tile, *img, *lbl;
    btn = lv_button_create(parent);
    lv_obj_set_size(btn, 124, 124);
    lv_obj_set_style_bg_color(btn, lv_color_hex(GNOME_CARD), 0);
    lv_obj_set_style_radius(btn, GNOME_RADIUS, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 4, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(0x000000), 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    /* Event user data is the app name, not the display label. */
    lv_obj_add_event_cb(btn, gnome_app_event, LV_EVENT_CLICKED, (void *)app);
    /* Coloured rounded icon tile. */
    tile = lv_obj_create(btn);
    lv_obj_set_size(tile, 64, 64);
    lv_obj_set_style_bg_color(tile, lv_color_hex(color), 0);
    lv_obj_set_style_radius(tile, GNOME_ICON_R, 0);
    lv_obj_set_style_border_width(tile, 0, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_align(tile, LV_ALIGN_TOP_MID, 0, 14);
    lv_obj_clear_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    {
        const lv_image_dsc_t *ic = fisix_icon_get(app);
        if (ic) {
            img = lv_image_create(tile);
            lv_image_set_src(img, ic);
            lv_obj_set_size(img, 48, 48);
            lv_obj_center(img);
        }
    }
    lbl = lv_label_create(btn);
    lv_label_set_text(lbl, display);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(GNOME_TEXT), 0);
    lv_obj_align(lbl, LV_ALIGN_BOTTOM_MID, 0, -10);
    return btn;
}

/* One dock icon: the app's accent colour, rounded, glyph centred. */
static void gnome_add_dock(lv_obj_t *parent, const char *app, uint32_t color, int y)
{
    lv_obj_t *btn, *img;
    btn = lv_button_create(parent);
    lv_obj_set_size(btn, 60, 60);
    lv_obj_set_pos(btn, 8, y);
    lv_obj_set_style_bg_color(btn, lv_color_hex(color), 0);
    lv_obj_set_style_radius(btn, GNOME_ICON_R, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 4, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(0x000000), 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_add_event_cb(btn, gnome_app_event, LV_EVENT_CLICKED, (void *)app);
    {
        const lv_image_dsc_t *ic = fisix_icon_get(app);
        if (ic) {
            img = lv_image_create(btn);
            lv_image_set_src(img, ic);
            lv_obj_set_size(img, 40, 40);
            lv_obj_center(img);
        }
    }
}

static lv_obj_t *gnome_add_grid_header(lv_obj_t *parent, const char *title, int sw)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(GNOME_TEXT), 0);
    lv_obj_set_width(lbl, sw - GNOME_DOCK_W - 48);
    return lbl;
}

void lvgl_win8_init(void)
{
    lv_obj_t *scr, *topbar, *dock, *lbl, *btn, *blbl;
    int32_t sw, sh;
    /* display = short label that fits a 124px card at font 14;
     * app = name handed to gui_open_app_public(). */
    static const struct { const char *display; const char *app; uint32_t color; } apps[] = {
        { "Terminal", "TERMINAL",   0x0078D7 },
        { "Files",    "FILES",      0x107C10 },
        { "NTFS",     "NTFS",       0x0078D7 },
        { "Nano",     "NANO",       0x5C2D91 },
        { "Calc",     "CALCULATOR", 0xD83B01 },
        { "Games",    "GAMES",      0x008272 },
        { "Gaming",   "GAMING",     0x5C2D91 },
        { "Pong",     "PONG",       0x038387 },
        { "Mines",    "MINESWEEPER",0xCA5010 },
        { "Snake",    "SNAKE",      0x107C10 },
        { "Browsy",   "BROWSY",     0x0078D7 },
        { "ReTerm",   "RETERM",     0x5C2D91 },
        { "Pathify",  "PATHIFY",    0xD83B01 },
        { "Settings", "SETTINGS",   0x69797E },
        { "Power",    "SHUTDOWN",   0xE81123 },
    };
    /* Page 1 extras. XCALC is a Debian GUI app, bridged natively
     * (deb_gui.c): xcalc from Debian x11-apps 7.7+9. No icon file
     * for it yet; the card renders without one, like any
     * icon-less app. */
    static const struct { const char *display; const char *app; uint32_t color; } more[] = {
        { "Clipong", "CLIPONG", 0x008272 },
        { "XCalc",   "XCALC",   0xD83B01 },
        { "Notepad", "NOTEPAD", 0x5C2D91 },
        { "Clock",   "CLOCK",   0x038387 },
        { "MS-DOS",  "MS-DOS",  0x107C10 },
        { "Paint",   "PAINT",   0xD83B01 },
        { "All Apps","ALL APPS",0x69797E },
    };
    static const struct { const char *app; uint32_t color; } dock_apps[] = {
        { "TERMINAL", 0x0078D7 },
        { "FILES",    0x107C10 },
        { "BROWSY",   0x0078D7 },
        { "NANO",     0x5C2D91 },
        { "CALCULATOR", 0xD83B01 },
        { "SETTINGS", 0x69797E },
        { "SHUTDOWN", 0xE81123 },
    };
    int i;
    scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(GNOME_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    sw = lv_display_get_horizontal_resolution(0);
    sh = lv_display_get_vertical_resolution(0);

    /* ---- Top bar ---- */
    topbar = lv_obj_create(scr);
    lv_obj_set_size(topbar, sw, GNOME_TOP_H);
    lv_obj_set_pos(topbar, 0, 0);
    lv_obj_set_style_bg_color(topbar, lv_color_hex(GNOME_TOPBAR), 0);
    lv_obj_set_style_radius(topbar, 0, 0);
    lv_obj_set_style_border_width(topbar, 0, 0);
    lv_obj_set_style_pad_all(topbar, 0, 0);
    btn = lv_button_create(topbar);
    lv_obj_set_size(btn, 110, 28);
    lv_obj_align(btn, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(GNOME_BTN), 0);
    lv_obj_set_style_radius(btn, 14, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    blbl = lv_label_create(btn);
    lv_label_set_text(blbl, "Activities");
    lv_obj_set_style_text_font(blbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(blbl, lv_color_hex(GNOME_TEXT), 0);
    lv_obj_center(blbl);
    lv_obj_add_event_cb(btn, gnome_activities_event, LV_EVENT_CLICKED, 0);
    gnome_clock = lv_label_create(topbar);
    lv_label_set_text(gnome_clock, "FISIXOS");
    lv_obj_set_style_text_font(gnome_clock, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(gnome_clock, lv_color_hex(GNOME_TEXT), 0);
    lv_obj_align(gnome_clock, LV_ALIGN_CENTER, 0, 0);
    lbl = lv_label_create(topbar);
    lv_label_set_text(lbl, "FISIXOS");
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(GNOME_MUTED), 0);
    lv_obj_align(lbl, LV_ALIGN_RIGHT_MID, -16, 0);

    /* ---- App grid (tileview, page 0 = main, page 1 = all apps) ---- */
    gnome_tv = lv_tileview_create(scr);
    lv_obj_set_size(gnome_tv, sw - GNOME_DOCK_W, sh - GNOME_TOP_H);
    lv_obj_set_pos(gnome_tv, GNOME_DOCK_W, GNOME_TOP_H);
    lv_obj_set_scrollbar_mode(gnome_tv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_opa(gnome_tv, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(gnome_tv, 0, 0);
    lv_obj_set_style_pad_all(gnome_tv, 0, 0);
    {
        lv_obj_t *page0 = lv_tileview_add_tile(gnome_tv, 0, 0, LV_DIR_RIGHT);
        lv_obj_set_flex_flow(page0, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_flex_align(page0, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_all(page0, 24, 0);
        lv_obj_set_style_pad_gap(page0, 16, 0);
        gnome_add_grid_header(page0, "Applications", sw);
        lbl = lv_label_create(page0);
        lv_label_set_text(lbl, "Click an app to open it  -  Activities shows all apps  -  Esc: back");
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(GNOME_MUTED), 0);
        lv_obj_set_width(lbl, sw - GNOME_DOCK_W - 48);
        for (i = 0; i < (int)(sizeof(apps) / sizeof(apps[0])); i++)
            gnome_add_app(page0, apps[i].display, apps[i].app, apps[i].color);
    }
    {
        lv_obj_t *page1 = lv_tileview_add_tile(gnome_tv, 1, 0, LV_DIR_LEFT);
        lv_obj_set_flex_flow(page1, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_flex_align(page1, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_all(page1, 24, 0);
        lv_obj_set_style_pad_gap(page1, 16, 0);
        gnome_add_grid_header(page1, "All Apps", sw);
        lbl = lv_label_create(page1);
        lv_label_set_text(lbl, "Activities goes back to the main grid");
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(GNOME_MUTED), 0);
        lv_obj_set_width(lbl, sw - GNOME_DOCK_W - 48);
        for (i = 0; i < (int)(sizeof(more) / sizeof(more[0])); i++)
            gnome_add_app(page1, more[i].display, more[i].app, more[i].color);
    }

    /* ---- Dock (left, on top of the grid) ---- */
    dock = lv_obj_create(scr);
    lv_obj_set_size(dock, GNOME_DOCK_W, sh - GNOME_TOP_H);
    lv_obj_set_pos(dock, 0, GNOME_TOP_H);
    lv_obj_set_style_bg_color(dock, lv_color_hex(GNOME_DOCK), 0);
    lv_obj_set_style_radius(dock, 0, 0);
    lv_obj_set_style_border_width(dock, 0, 0);
    lv_obj_set_style_pad_all(dock, 0, 0);
    for (i = 0; i < (int)(sizeof(dock_apps) / sizeof(dock_apps[0])); i++)
        gnome_add_dock(dock, dock_apps[i].app, dock_apps[i].color, 16 + i * 72);
    /* Show Apps button at the bottom of the dock. */
    btn = lv_button_create(dock);
    lv_obj_set_size(btn, 60, 60);
    lv_obj_set_pos(btn, 8, sh - GNOME_TOP_H - 76);
    lv_obj_set_style_bg_color(btn, lv_color_hex(GNOME_BTN), 0);
    lv_obj_set_style_radius(btn, GNOME_ICON_R, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    blbl = lv_label_create(btn);
    lv_label_set_text(blbl, "Apps");
    lv_obj_set_style_text_font(blbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(blbl, lv_color_hex(GNOME_TEXT), 0);
    lv_obj_center(blbl);
    lv_obj_add_event_cb(btn, gnome_activities_event, LV_EVENT_CLICKED, 0);

    /* Toast, hidden until an app is pressed. */
    gnome_toast = lv_label_create(scr);
    lv_label_set_text(gnome_toast, "");
    lv_obj_set_style_text_font(gnome_toast, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(gnome_toast, lv_color_hex(GNOME_TEXT), 0);
    lv_obj_set_style_bg_color(gnome_toast, lv_color_hex(GNOME_TOPBAR), 0);
    lv_obj_set_style_bg_opa(gnome_toast, LV_OPA_90, 0);
    lv_obj_set_style_radius(gnome_toast, GNOME_RADIUS, 0);
    lv_obj_set_style_pad_all(gnome_toast, 12, 0);
    lv_obj_set_style_shadow_width(gnome_toast, 8, 0);
    lv_obj_set_style_shadow_opa(gnome_toast, LV_OPA_50, 0);
    lv_obj_set_style_shadow_color(gnome_toast, lv_color_hex(0x000000), 0);
    lv_obj_align(gnome_toast, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_add_flag(gnome_toast, LV_OBJ_FLAG_HIDDEN);

    /* Clock timer: 1 second, label only rewritten on change. */
    gnome_clock_update(0);
    lv_timer_create(gnome_clock_update, 1000, 0);
}

void lvgl_win8_show(void)
{
    lv_obj_invalidate(lv_screen_active());
    lv_timer_handler();
}

void lvgl_win8_resume(void)
{
    lvgl_port_resume();
    lvgl_win8_show();
}
