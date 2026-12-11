/* Rebound OS launcher — Microsoft Launcher-like home screen for
 * FisixOS mobile. See lvgl_rebound.h for the layout and the
 * wired-vs-stubbed list. No Microsoft code, assets, logos or
 * branding are used: behaviour and layout only, in Rebound's
 * own colours. */
#include "lvgl_rebound.h"
#include "lvgl_port.h"
#include "lvgl_apps.h"
#include "icons_generated.h"
#include "generic.h"
#include "gui.h"

#include "lvgl.h"

/* Rebound palette: deep blue-grey, brighter accent than GNOME. */
#define RB_BG        0x1E2A38
#define RB_CARD      0x2A3A4D
#define RB_BAR       0x16202C
#define RB_BTN       0x3D5A73
#define RB_ACCENT    0x2E9BE6
#define RB_TEXT      0xFFFFFF
#define RB_MUTED     0xA8C0D4
#define RB_RADIUS    20
#define RB_ICON_R    16
#define RB_DOCK_H    84

/* Every app the launcher can open. display = label shown;
 * app = name handed to gui_open_app_public(). */
static const struct { const char *display; const char *app; uint32_t color; } rb_apps[] = {
    { "Terminal", "TERMINAL",   0x0078D7 },
    { "Files",    "FILES",      0x107C10 },
    { "NTFS",     "NTFS",       0x0078D7 },
    { "Nano",     "NANO",       0x5C2D91 },
    { "Calc",     "CALCULATOR", 0xD83B01 },
    { "Games",    "GAMES",      0x008272 },
    { "Pong",     "PONG",       0x038387 },
    { "Mines",    "MINESWEEPER",0xCA5010 },
    { "Snake",    "SNAKE",      0x107C10 },
    { "Browsy",   "BROWSY",     0x0078D7 },
    { "ReTerm",   "RETERM",     0x5C2D91 },
    { "Pathify",  "PATHIFY",    0xD83B01 },
    { "Settings", "SETTINGS",   0x69797E },
    { "Power",    "SHUTDOWN",   0xE81123 },
    { "Clipong",  "CLIPONG",    0x008272 },
    { "XCalc",    "XCALC",      0xD83B01 },
    { "Notepad",  "NOTEPAD",    0x5C2D91 },
    { "Clock",    "CLOCK",      0x038387 },
    { "MS-DOS",   "MS-DOS",     0x107C10 },
    { "Paint",    "PAINT",      0xD83B01 },
    { "All Apps", "ALL APPS",   0x69797E },
};
#define RB_NAPPS (int)(sizeof(rb_apps) / sizeof(rb_apps[0]))

/* Drawer order: alphabetical by display name (indices into rb_apps). */
static const int rb_drawer_order[] = {
    20, /* All Apps */
    9,  /* Browsy */
    4,  /* Calc */
    14, /* Clipong */
    17, /* Clock */
    1,  /* Files */
    5,  /* Games */
    7,  /* Mines */
    18, /* MS-DOS */
    3,  /* Nano */
    16, /* Notepad */
    2,  /* NTFS */
    19, /* Paint */
    11, /* Pathify */
    6,  /* Pong */
    13, /* Power */
    10, /* ReTerm */
    12, /* Settings */
    8,  /* Snake */
    0,  /* Terminal */
    15, /* XCalc */
};
#define RB_NDRAWER (int)(sizeof(rb_drawer_order) / sizeof(rb_drawer_order[0]))

static const struct { const char *app; uint32_t color; } rb_favs[] = {
    { "TERMINAL", 0x0078D7 },
    { "FILES",    0x107C10 },
    { "BROWSY",   0x0078D7 },
    { "NANO",     0x5C2D91 },
    { "CALCULATOR", 0xD83B01 },
    { "GAMES",    0x008272 },
    { "PONG",     0x038387 },
    { "SNAKE",    0x107C10 },
};
static const struct { const char *app; uint32_t color; } rb_dock[] = {
    { "TERMINAL", 0x0078D7 },
    { "FILES",    0x107C10 },
    { "BROWSY",   0x0078D7 },
    { "SETTINGS", 0x69797E },
    { "SHUTDOWN", 0xE81123 },
};
static const struct { const char *task; const char *app; } rb_tasks[] = {
    { "Play a game of Pong", "PONG" },
    { "Write a note in Nano", "NANO" },
    { "Browse the web in Browsy", "BROWSY" },
};

static lv_obj_t *rb_tv = 0;
static lv_obj_t *rb_toast = 0;
static lv_obj_t *rb_clock = 0;
static lv_obj_t *rb_date = 0;
static lv_obj_t *rb_feed_date = 0;
static lv_obj_t *rb_search = 0;
static lv_obj_t *rb_kb = 0;
static lv_obj_t *rb_recent_lbl = 0;
static char rb_clock_buf[40];
static char rb_date_buf[40];
static char rb_recent[3][16];
static int rb_recent_n = 0;

/* ---- small string helpers (no libc in the kernel) ---- */
static int rb_streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static void rb_copy(char *dst, const char *src, int max)
{
    int i = 0;
    while (src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}
/* Case-insensitive substring: 1 if needle occurs in haystack. */
static int rb_contains_ci(const char *hay, const char *needle)
{
    int i, j;
    if (!*needle) return 1;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j]; j++) {
            char h = hay[i + j], n = needle[j];
            if (!h) return 0;
            if (h >= 'A' && h <= 'Z') h += 32;
            if (n >= 'A' && n <= 'Z') n += 32;
            if (h != n) break;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}
static const char *rb_display_for(const char *app)
{
    int i;
    for (i = 0; i < RB_NAPPS; i++)
        if (rb_streq(rb_apps[i].app, app)) return rb_apps[i].display;
    return app;
}
static uint32_t rb_color_for(const char *app)
{
    int i;
    for (i = 0; i < RB_NAPPS; i++)
        if (rb_streq(rb_apps[i].app, app)) return rb_apps[i].color;
    return 0x69797E;
}

static void rb_toast_hide(lv_timer_t *t)
{
    (void)t;
    if (rb_toast) lv_obj_add_flag(rb_toast, LV_OBJ_FLAG_HIDDEN);
}
static void rb_toast_show(const char *name)
{
    char buf[64];
    int i = 0;
    const char *p;
    if (!rb_toast) return;
    p = "OPENING ";
    while (*p && i < 60) buf[i++] = *p++;
    p = name;
    while (*p && i < 60) buf[i++] = *p++;
    buf[i] = 0;
    lv_label_set_text(rb_toast, buf);
    lv_obj_clear_flag(rb_toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_create(rb_toast_hide, 2000, 0);
}

/* Record an opened app in the feed's Recent list (most recent
 * first, no duplicates, max 3) and refresh its label. */
static void rb_note_recent(const char *app)
{
    char tmp[3][16];
    int i, n = 0;
    if (!app) return;
    rb_copy(tmp[n++], app, 16);
    for (i = 0; i < rb_recent_n; i++)
        if (!rb_streq(rb_recent[i], app) && n < 3) rb_copy(tmp[n++], rb_recent[i], 16);
    for (i = 0; i < n; i++) rb_copy(rb_recent[i], tmp[i], 16);
    rb_recent_n = n;
    if (rb_recent_lbl) {
        char buf[96];
        int j = 0;
        const char *p;
        if (n == 0) {
            lv_label_set_text(rb_recent_lbl, "No apps opened yet");
            return;
        }
        for (i = 0; i < n; i++) {
            if (i) { buf[j++] = ','; buf[j++] = ' '; }
            p = rb_display_for(rb_recent[i]);
            while (*p && j < 90) buf[j++] = *p++;
        }
        buf[j] = 0;
        lv_label_set_text(rb_recent_lbl, buf);
    }
}

static void rb_open_app(const char *name)
{
    if (!name) return;
    rb_toast_show(name);
    rb_note_recent(name);
    if (lvgl_apps_show(name)) return;
    lvgl_port_suspend();
    gui_open_app_public(name);
}
static void rb_app_event(lv_event_t *e)
{
    rb_open_app((const char *)lv_event_get_user_data(e));
}

/* ---- RTC clock/date (real CMOS RTC, minute-granular) ---- */
static void rb_clock_update(lv_timer_t *t)
{
    static const char *months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    rtc_time_t rt;
    char tbuf[40], dbuf[40];
    int i = 0, j;
    (void)t;
    if (!generic_rtc_read(&rt)) {
        if (rb_clock) lv_label_set_text(rb_clock, "REBOUND");
        if (rb_date) lv_label_set_text(rb_date, "Rebound OS");
        if (rb_feed_date) lv_label_set_text(rb_feed_date, "Rebound OS");
        return;
    }
    tbuf[i++] = (char)('0' + rt.hour / 10);
    tbuf[i++] = (char)('0' + rt.hour % 10);
    tbuf[i++] = ':';
    tbuf[i++] = (char)('0' + rt.minute / 10);
    tbuf[i++] = (char)('0' + rt.minute % 10);
    tbuf[i] = 0;
    j = 0;
    if (rt.day >= 10) dbuf[j++] = (char)('0' + rt.day / 10);
    dbuf[j++] = (char)('0' + rt.day % 10);
    dbuf[j++] = ' ';
    if (rt.month >= 1 && rt.month <= 12) {
        const char *m = months[rt.month - 1];
        while (*m) dbuf[j++] = *m++;
    }
    dbuf[j++] = ' ';
    dbuf[j++] = (char)('0' + (rt.year / 1000) % 10);
    dbuf[j++] = (char)('0' + (rt.year / 100) % 10);
    dbuf[j++] = (char)('0' + (rt.year / 10) % 10);
    dbuf[j++] = (char)('0' + rt.year % 10);
    dbuf[j] = 0;
    for (i = 0; tbuf[i]; i++)
        if (rb_clock_buf[i] != tbuf[i]) break;
    if (tbuf[i]) {
        rb_copy(rb_clock_buf, tbuf, 40);
        if (rb_clock) lv_label_set_text(rb_clock, rb_clock_buf);
    }
    for (i = 0; dbuf[i]; i++)
        if (rb_date_buf[i] != dbuf[i]) break;
    if (dbuf[i]) {
        rb_copy(rb_date_buf, dbuf, 40);
        if (rb_date) lv_label_set_text(rb_date, rb_date_buf);
        if (rb_feed_date) lv_label_set_text(rb_feed_date, rb_date_buf);
    }
}

/* ---- drawer search ---- */
static lv_obj_t *rb_drawer_rows[RB_NDRAWER];
static void rb_filter_drawer(void)
{
    const char *q = rb_search ? lv_textarea_get_text(rb_search) : "";
    int i;
    for (i = 0; i < RB_NDRAWER; i++) {
        const char *disp = rb_apps[rb_drawer_order[i]].display;
        if (!rb_drawer_rows[i]) continue;
        if (rb_contains_ci(disp, q))
            lv_obj_clear_flag(rb_drawer_rows[i], LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(rb_drawer_rows[i], LV_OBJ_FLAG_HIDDEN);
    }
}
static void rb_search_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        rb_filter_drawer();
    } else if (code == LV_EVENT_FOCUSED || code == LV_EVENT_CLICKED) {
        if (rb_kb) lv_obj_clear_flag(rb_kb, LV_OBJ_FLAG_HIDDEN);
    }
}
static void rb_kb_done_event(lv_event_t *e)
{
    (void)e;
    if (rb_kb) lv_obj_add_flag(rb_kb, LV_OBJ_FLAG_HIDDEN);
    if (rb_search) lv_obj_clear_state(rb_search, LV_STATE_FOCUSED);
}
/* One on-screen keyboard key. The vendored LVGL tree ships the
 * keyboard widget's headers but not its .c, so the drawer
 * keyboard is built from plain buttons instead. */
static void rb_key_event(lv_event_t *e)
{
    const char *key = (const char *)lv_event_get_user_data(e);
    if (!key || !rb_search) return;
    if (rb_streq(key, "DONE")) {
        rb_kb_done_event(e);
        return;
    }
    if (rb_streq(key, "DEL")) {
        lv_textarea_delete_char(rb_search);
        return;
    }
    if (rb_streq(key, "SPACE")) {
        lv_textarea_add_text(rb_search, " ");
        return;
    }
    lv_textarea_add_text(rb_search, key);
}
static void rb_add_key(lv_obj_t *parent, const char *key, int w)
{
    lv_obj_t *btn, *lbl;
    btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, 56);
    lv_obj_set_style_bg_color(btn, lv_color_hex(RB_BTN), 0);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_add_event_cb(btn, rb_key_event, LV_EVENT_CLICKED, (void *)key);
    lbl = lv_label_create(btn);
    lv_label_set_text(lbl, rb_streq(key, "SPACE") ? "space" : rb_streq(key, "DEL") ? "DEL" : rb_streq(key, "DONE") ? "Done" : key);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(RB_TEXT), 0);
    lv_obj_center(lbl);
}
static void rb_goto_drawer_event(lv_event_t *e)
{
    (void)e;
    if (!rb_tv) return;
    lv_tileview_set_tile_by_index(rb_tv, 2, 0, LV_ANIM_OFF);
    if (rb_search) lv_obj_add_state(rb_search, LV_STATE_FOCUSED);
    if (rb_kb) lv_obj_clear_flag(rb_kb, LV_OBJ_FLAG_HIDDEN);
}
static void rb_goto_home_event(lv_event_t *e)
{
    (void)e;
    if (rb_tv) lv_tileview_set_tile_by_index(rb_tv, 1, 0, LV_ANIM_OFF);
}

/* ---- widget builders ---- */
static lv_obj_t *rb_card(lv_obj_t *parent, int32_t w, int32_t h, int32_t x, int32_t y)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_size(c, w, h);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_style_bg_color(c, lv_color_hex(RB_CARD), 0);
    lv_obj_set_style_radius(c, RB_RADIUS, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_shadow_width(c, 4, 0);
    lv_obj_set_style_shadow_opa(c, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(c, lv_color_hex(0x000000), 0);
    lv_obj_set_style_pad_all(c, 0, 0);
    return c;
}
static void rb_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                     uint32_t color, int32_t x, int32_t y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
}
/* One home favourite: coloured rounded icon + name underneath. */
static void rb_add_fav(lv_obj_t *parent, const char *app, uint32_t color, int x, int y)
{
    lv_obj_t *btn, *tile, *img, *lbl;
    btn = lv_button_create(parent);
    lv_obj_set_size(btn, 108, 108);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_bg_color(btn, lv_color_hex(RB_CARD), 0);
    lv_obj_set_style_radius(btn, RB_RADIUS, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 4, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(0x000000), 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_add_event_cb(btn, rb_app_event, LV_EVENT_CLICKED, (void *)app);
    tile = lv_obj_create(btn);
    lv_obj_set_size(tile, 56, 56);
    lv_obj_set_style_bg_color(tile, lv_color_hex(color), 0);
    lv_obj_set_style_radius(tile, RB_ICON_R, 0);
    lv_obj_set_style_border_width(tile, 0, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_align(tile, LV_ALIGN_TOP_MID, 0, 12);
    lv_obj_clear_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    {
        const lv_image_dsc_t *ic = fisix_icon_get(app);
        if (ic) {
            img = lv_image_create(tile);
            lv_image_set_src(img, ic);
            lv_obj_set_size(img, 40, 40);
            lv_obj_center(img);
        }
    }
    lbl = lv_label_create(btn);
    lv_label_set_text(lbl, rb_display_for(app));
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(RB_TEXT), 0);
    lv_obj_align(lbl, LV_ALIGN_BOTTOM_MID, 0, -8);
}
/* One dock icon. */
static void rb_add_dock_icon(lv_obj_t *parent, const char *app, uint32_t color, int x)
{
    lv_obj_t *btn, *img;
    btn = lv_button_create(parent);
    lv_obj_set_size(btn, 64, 64);
    lv_obj_set_pos(btn, x, 10);
    lv_obj_set_style_bg_color(btn, lv_color_hex(color), 0);
    lv_obj_set_style_radius(btn, RB_ICON_R, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 4, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(0x000000), 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_add_event_cb(btn, rb_app_event, LV_EVENT_CLICKED, (void *)app);
    {
        const lv_image_dsc_t *ic = fisix_icon_get(app);
        if (ic) {
            img = lv_image_create(btn);
            lv_image_set_src(img, ic);
            lv_obj_set_size(img, 44, 44);
            lv_obj_center(img);
        }
    }
}

void lvgl_rebound_init(void)
{
    lv_obj_t *scr, *home, *feed, *drawer, *lbl, *btn, *blbl;
    int32_t sw, sh;
    int i;
    scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(RB_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    sw = lv_display_get_horizontal_resolution(0);
    sh = lv_display_get_vertical_resolution(0);
    rb_clock_buf[0] = 0;
    rb_date_buf[0] = 0;

    rb_tv = lv_tileview_create(scr);
    lv_obj_set_size(rb_tv, sw, sh);
    lv_obj_set_pos(rb_tv, 0, 0);
    lv_obj_set_scrollbar_mode(rb_tv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_opa(rb_tv, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(rb_tv, 0, 0);
    lv_obj_set_style_pad_all(rb_tv, 0, 0);

    /* ================= Feed (Glance) — tile 0 ================= */
    feed = lv_tileview_add_tile(rb_tv, 0, 0, LV_DIR_RIGHT);
    lv_obj_set_style_pad_all(feed, 0, 0);
    rb_label(feed, "Glance", &lv_font_montserrat_28, RB_TEXT, 24, 20);
    rb_feed_date = lv_label_create(feed);
    lv_label_set_text(rb_feed_date, "Rebound OS");
    lv_obj_set_style_text_font(rb_feed_date, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(rb_feed_date, lv_color_hex(RB_MUTED), 0);
    lv_obj_set_pos(rb_feed_date, 24, 60);
    /* Calendar card: real date, no event backend (says so). */
    {
        lv_obj_t *c = rb_card(feed, sw - 48, 110, 24, 96);
        rb_label(c, "Calendar", &lv_font_montserrat_20, RB_TEXT, 16, 12);
        lbl = lv_label_create(c);
        lv_label_set_text(lbl, "Today - no events connected yet");
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(RB_MUTED), 0);
        lv_obj_set_pos(lbl, 16, 48);
        lbl = lv_label_create(c);
        lv_label_set_text(lbl, "Your calendar is not connected");
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(RB_MUTED), 0);
        lv_obj_set_pos(lbl, 16, 74);
    }
    /* Tasks card: each task opens the app it names (wired). */
    {
        lv_obj_t *c = rb_card(feed, sw - 48, 190, 24, 222);
        rb_label(c, "Tasks", &lv_font_montserrat_20, RB_TEXT, 16, 12);
        for (i = 0; i < (int)(sizeof(rb_tasks) / sizeof(rb_tasks[0])); i++) {
            btn = lv_button_create(c);
            lv_obj_set_size(btn, sw - 80, 40);
            lv_obj_set_pos(btn, 16, 48 + i * 48);
            lv_obj_set_style_bg_color(btn, lv_color_hex(RB_BTN), 0);
            lv_obj_set_style_radius(btn, 12, 0);
            lv_obj_set_style_border_width(btn, 0, 0);
            lv_obj_set_style_pad_all(btn, 0, 0);
            lv_obj_add_event_cb(btn, rb_app_event, LV_EVENT_CLICKED, (void *)rb_tasks[i].app);
            blbl = lv_label_create(btn);
            lv_label_set_text(blbl, rb_tasks[i].task);
            lv_obj_set_style_text_font(blbl, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(blbl, lv_color_hex(RB_TEXT), 0);
            lv_obj_center(blbl);
        }
    }
    /* Recent card: the last apps actually opened (in memory). */
    {
        lv_obj_t *c = rb_card(feed, sw - 48, 110, 24, 428);
        rb_label(c, "Recent", &lv_font_montserrat_20, RB_TEXT, 16, 12);
        rb_recent_lbl = lv_label_create(c);
        lv_label_set_text(rb_recent_lbl, "No apps opened yet");
        lv_obj_set_style_text_font(rb_recent_lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(rb_recent_lbl, lv_color_hex(RB_MUTED), 0);
        lv_obj_set_pos(rb_recent_lbl, 16, 48);
    }
    /* News card: stub, no feed (says so). */
    {
        lv_obj_t *c = rb_card(feed, sw - 48, 90, 24, 554);
        rb_label(c, "News", &lv_font_montserrat_20, RB_TEXT, 16, 12);
        lbl = lv_label_create(c);
        lv_label_set_text(lbl, "News needs internet - connect Wi-Fi in Settings");
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(RB_MUTED), 0);
        lv_obj_set_pos(lbl, 16, 48);
    }
    rb_label(feed, "Swipe left for Home", &lv_font_montserrat_14, RB_MUTED, 24, sh - 32);

    /* ================= Home — tile 1 ================= */
    home = lv_tileview_add_tile(rb_tv, 1, 0, LV_DIR_LEFT | LV_DIR_RIGHT);
    lv_obj_set_style_pad_all(home, 0, 0);
    /* Search pill: opens the drawer with the keyboard up. */
    btn = lv_button_create(home);
    lv_obj_set_size(btn, sw - 48, 56);
    lv_obj_set_pos(btn, 24, 16);
    lv_obj_set_style_bg_color(btn, lv_color_hex(RB_CARD), 0);
    lv_obj_set_style_radius(btn, 28, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 4, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(0x000000), 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_add_event_cb(btn, rb_goto_drawer_event, LV_EVENT_CLICKED, 0);
    blbl = lv_label_create(btn);
    lv_label_set_text(blbl, "Search apps, files, web");
    lv_obj_set_style_text_font(blbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(blbl, lv_color_hex(RB_MUTED), 0);
    lv_obj_align(blbl, LV_ALIGN_LEFT_MID, 20, 0);
    /* Clock widget + weather card, side by side. */
    {
        lv_obj_t *c = rb_card(home, (sw - 72) / 2, 150, 24, 88);
        rb_clock = lv_label_create(c);
        lv_label_set_text(rb_clock, "REBOUND");
        lv_obj_set_style_text_font(rb_clock, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(rb_clock, lv_color_hex(RB_TEXT), 0);
        lv_obj_set_pos(rb_clock, 16, 16);
        rb_date = lv_label_create(c);
        lv_label_set_text(rb_date, "Rebound OS");
        lv_obj_set_style_text_font(rb_date, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(rb_date, lv_color_hex(RB_MUTED), 0);
        lv_obj_set_pos(rb_date, 16, 64);
        rb_label(c, "Clock", &lv_font_montserrat_14, RB_MUTED, 16, 100);
    }
    {
        lv_obj_t *c = rb_card(home, (sw - 72) / 2, 150, 36 + (sw - 72) / 2, 88);
        rb_label(c, "Weather", &lv_font_montserrat_20, RB_TEXT, 16, 12);
        lbl = lv_label_create(c);
        lv_label_set_text(lbl, "No weather data yet");
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(RB_MUTED), 0);
        lv_obj_set_pos(lbl, 16, 48);
        lbl = lv_label_create(c);
        lv_label_set_text(lbl, "FisixOS has no weather service");
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(RB_MUTED), 0);
        lv_obj_set_pos(lbl, 16, 74);
    }
    /* Favourites grid: 4 per row, 2 rows. */
    rb_label(home, "Favourites", &lv_font_montserrat_20, RB_TEXT, 24, 258);
    for (i = 0; i < (int)(sizeof(rb_favs) / sizeof(rb_favs[0])); i++) {
        int col = i % 4, row = i / 4;
        rb_add_fav(home, rb_favs[i].app, rb_favs[i].color,
                   24 + col * 124, 296 + row * 124);
    }
    rb_label(home, "Swipe right: Glance feed   |   Swipe left: all apps",
             &lv_font_montserrat_14, RB_MUTED, 24, 560);
    /* Dock along the bottom. */
    {
        lv_obj_t *dock = lv_obj_create(home);
        lv_obj_set_size(dock, sw, RB_DOCK_H);
        lv_obj_set_pos(dock, 0, sh - RB_DOCK_H);
        lv_obj_set_style_bg_color(dock, lv_color_hex(RB_BAR), 0);
        lv_obj_set_style_radius(dock, 0, 0);
        lv_obj_set_style_border_width(dock, 0, 0);
        lv_obj_set_style_pad_all(dock, 0, 0);
        for (i = 0; i < (int)(sizeof(rb_dock) / sizeof(rb_dock[0])); i++)
            /* 5 icons of 64px, evenly spread: gap = (sw-48-5*64)/4. */
            rb_add_dock_icon(dock, rb_dock[i].app, rb_dock[i].color,
                             24 + i * (64 + (sw - 48 - 5 * 64) / 4));
    }

    /* ================= App drawer — tile 2 ================= */
    drawer = lv_tileview_add_tile(rb_tv, 2, 0, LV_DIR_LEFT);
    lv_obj_set_style_pad_all(drawer, 0, 0);
    rb_label(drawer, "All apps", &lv_font_montserrat_28, RB_TEXT, 24, 20);
    btn = lv_button_create(drawer);
    lv_obj_set_size(btn, 110, 36);
    lv_obj_set_pos(btn, sw - 134, 20);
    lv_obj_set_style_bg_color(btn, lv_color_hex(RB_BTN), 0);
    lv_obj_set_style_radius(btn, 18, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_add_event_cb(btn, rb_goto_home_event, LV_EVENT_CLICKED, 0);
    blbl = lv_label_create(btn);
    lv_label_set_text(blbl, "Home");
    lv_obj_set_style_text_font(blbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(blbl, lv_color_hex(RB_TEXT), 0);
    lv_obj_center(blbl);
    /* Search box + on-screen keyboard (hidden until focused). */
    rb_search = lv_textarea_create(drawer);
    lv_obj_set_size(rb_search, sw - 48, 52);
    lv_obj_set_pos(rb_search, 24, 66);
    lv_textarea_set_one_line(rb_search, true);
    lv_textarea_set_placeholder_text(rb_search, "Search apps");
    lv_obj_set_style_bg_color(rb_search, lv_color_hex(RB_CARD), 0);
    lv_obj_set_style_radius(rb_search, 26, 0);
    lv_obj_set_style_border_width(rb_search, 0, 0);
    lv_obj_set_style_text_font(rb_search, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(rb_search, lv_color_hex(RB_TEXT), 0);
    lv_obj_add_event_cb(rb_search, rb_search_event, LV_EVENT_ALL, 0);
    /* Drawer rows: alphabetical, each a full-width button. */
    {
        lv_obj_t *list = lv_obj_create(drawer);
        lv_obj_set_size(list, sw - 48, sh - 66 - 52 - 24);
        lv_obj_set_pos(list, 24, 66 + 52 + 12);
        lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_all(list, 0, 0);
        lv_obj_set_style_pad_gap(list, 8, 0);
        lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(list, 0, 0);
        lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
        for (i = 0; i < RB_NDRAWER; i++) {
            const char *app = rb_apps[rb_drawer_order[i]].app;
            uint32_t color = rb_apps[rb_drawer_order[i]].color;
            const char *disp = rb_apps[rb_drawer_order[i]].display;
            lv_obj_t *row, *tile, *img, *rlbl;
            row = lv_button_create(list);
            lv_obj_set_size(row, sw - 48, 56);
            lv_obj_set_style_bg_color(row, lv_color_hex(RB_CARD), 0);
            lv_obj_set_style_radius(row, 14, 0);
            lv_obj_set_style_border_width(row, 0, 0);
            lv_obj_set_style_pad_all(row, 0, 0);
            lv_obj_add_event_cb(row, rb_app_event, LV_EVENT_CLICKED, (void *)app);
            tile = lv_obj_create(row);
            lv_obj_set_size(tile, 40, 40);
            lv_obj_set_style_bg_color(tile, lv_color_hex(color), 0);
            lv_obj_set_style_radius(tile, 10, 0);
            lv_obj_set_style_border_width(tile, 0, 0);
            lv_obj_set_style_pad_all(tile, 0, 0);
            lv_obj_align(tile, LV_ALIGN_LEFT_MID, 8, 0);
            lv_obj_clear_flag(tile, LV_OBJ_FLAG_CLICKABLE);
            {
                const lv_image_dsc_t *ic = fisix_icon_get(app);
                if (ic) {
                    img = lv_image_create(tile);
                    lv_image_set_src(img, ic);
                    lv_obj_set_size(img, 28, 28);
                    lv_obj_center(img);
                }
            }
            rlbl = lv_label_create(row);
            lv_label_set_text(rlbl, disp);
            lv_obj_set_style_text_font(rlbl, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(rlbl, lv_color_hex(RB_TEXT), 0);
            lv_obj_align(rlbl, LV_ALIGN_LEFT_MID, 60, 0);
            rb_drawer_rows[i] = row;
        }
    }
    /* On-screen keyboard (plain buttons — the vendored LVGL tree
     * has no keyboard widget source). Hidden until the search
     * box is focused. */
    rb_kb = lv_obj_create(drawer);
    lv_obj_set_size(rb_kb, sw, 300);
    lv_obj_set_pos(rb_kb, 0, sh - 300);
    lv_obj_set_flex_flow(rb_kb, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(rb_kb, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_color(rb_kb, lv_color_hex(RB_BAR), 0);
    lv_obj_set_style_radius(rb_kb, 0, 0);
    lv_obj_set_style_border_width(rb_kb, 0, 0);
    lv_obj_set_style_pad_all(rb_kb, 12, 0);
    lv_obj_set_style_pad_gap(rb_kb, 6, 0);
    {
        static const char *row1[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0" };
        static const char *row2[] = { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p" };
        static const char *row3[] = { "a", "s", "d", "f", "g", "h", "j", "k", "l" };
        static const char *row4[] = { "z", "x", "c", "v", "b", "n", "m", "DEL" };
        int k;
        for (k = 0; k < 10; k++) rb_add_key(rb_kb, row1[k], 100);
        for (k = 0; k < 10; k++) rb_add_key(rb_kb, row2[k], 100);
        for (k = 0; k < 9; k++) rb_add_key(rb_kb, row3[k], 100);
        for (k = 0; k < 8; k++) rb_add_key(rb_kb, row4[k], 100);
        rb_add_key(rb_kb, "SPACE", 420);
        rb_add_key(rb_kb, "DONE", 200);
    }
    lv_obj_add_flag(rb_kb, LV_OBJ_FLAG_HIDDEN);

    /* Start on Home. */
    lv_tileview_set_tile_by_index(rb_tv, 1, 0, LV_ANIM_OFF);

    /* Toast, hidden until an app is pressed. */
    rb_toast = lv_label_create(scr);
    lv_label_set_text(rb_toast, "");
    lv_obj_set_style_text_font(rb_toast, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(rb_toast, lv_color_hex(RB_TEXT), 0);
    lv_obj_set_style_bg_color(rb_toast, lv_color_hex(RB_BAR), 0);
    lv_obj_set_style_bg_opa(rb_toast, LV_OPA_90, 0);
    lv_obj_set_style_radius(rb_toast, RB_RADIUS, 0);
    lv_obj_set_style_pad_all(rb_toast, 12, 0);
    lv_obj_set_style_shadow_width(rb_toast, 8, 0);
    lv_obj_set_style_shadow_opa(rb_toast, LV_OPA_50, 0);
    lv_obj_set_style_shadow_color(rb_toast, lv_color_hex(0x000000), 0);
    lv_obj_align(rb_toast, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_add_flag(rb_toast, LV_OBJ_FLAG_HIDDEN);

    rb_clock_update(0);
    lv_timer_create(rb_clock_update, 1000, 0);
}

void lvgl_rebound_show(void)
{
    lv_obj_invalidate(lv_screen_active());
    lv_timer_handler();
}

void lvgl_rebound_resume(void)
{
    lvgl_port_resume();
    lvgl_rebound_show();
}
