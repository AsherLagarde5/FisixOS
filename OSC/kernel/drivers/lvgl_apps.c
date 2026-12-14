/* FisixOS LVGL app screens — see lvgl_apps.h for the honest scope. */
#include "lvgl_apps.h"
#include "lvgl_port.h"
#include "lvgl_win8.h"
#include "lvgl_rebound.h"
#include "deb_gui.h"
#include "gui.h"
#include "generic.h"
#include "ntfs_kernel.h"

#include "lvgl.h"

/* ---- shared frame ---- */
static lv_obj_t *apps_start_scr = 0;
static lv_obj_t *apps_scr = 0;
static lv_obj_t *apps_out = 0;          /* output label of current screen */
static char apps_buf[2048];
static int apps_len = 0;

static void apps_full_event(lv_event_t *e);

static void apps_back_event(lv_event_t *e)
{
    (void)e;
    lvgl_apps_back();
}

static void apps_clear_out(void)
{
    apps_len = 0;
    apps_buf[0] = 0;
    if (apps_out) lv_label_set_text(apps_out, "");
}

static void apps_line(const char *s)
{
    int i = 0;
    if (!apps_out) return;
    while (s[i] && apps_len < 2000) apps_buf[apps_len++] = s[i++];
    if (apps_len < 2000) apps_buf[apps_len++] = '\n';
    apps_buf[apps_len] = 0;
    lv_label_set_text(apps_out, apps_buf);
}

/* New screen with a title bar + BACK button. Returns the content area. */
static lv_obj_t *apps_frame(const char *title)
{
    lv_obj_t *bar, *lbl, *back, *content;
    if (!apps_start_scr) apps_start_scr = lv_screen_active();
    apps_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(apps_scr, lv_color_hex(0x1B1B1B), 0);
    lv_obj_set_scrollbar_mode(apps_scr, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_all(apps_scr, 0, 0);
    bar = lv_obj_create(apps_scr);
    lv_obj_set_size(bar, 1280, 56);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x0078D7), 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    back = lv_button_create(bar);
    lv_obj_set_size(back, 90, 40);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_style_bg_color(back, lv_color_hex(0x005A9E), 0);
    lbl = lv_label_create(back);
    lv_label_set_text(lbl, "< BACK");
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(back, apps_back_event, LV_EVENT_CLICKED, 0);
    lbl = lv_label_create(bar);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 112, 0);
    content = lv_obj_create(apps_scr);
    lv_obj_set_size(content, 1280, 664);
    lv_obj_set_pos(content, 0, 56);
    lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(content, lv_color_hex(0x1B1B1B), 0);
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_pad_all(content, 0, 0);
    lv_screen_load(apps_scr);
    apps_out = 0;
    apps_clear_out();
    return content;
}

static lv_obj_t *apps_out_label(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, "");
    lv_obj_set_pos(lbl, x, y);
    lv_obj_set_size(lbl, w, h);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xE8E8E8), 0);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    apps_out = lbl;
    return lbl;
}

static void apps_cmd_button(lv_obj_t *parent, const char *text, int x, int y,
                            lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_t *l;
    lv_obj_set_size(b, 150, 44);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x0067C0), 0);
    lv_obj_set_style_radius(b, 20, 0);
    l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
}

/* Small button for the 40px bookmarks bar (a full 44px button
 * overflows the bar and gets clipped). */
static void apps_cmd_button_small(lv_obj_t *parent, const char *text, int x, int y,
                                  lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_t *l;
    lv_obj_set_size(b, 150, 32);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x0067C0), 0);
    lv_obj_set_style_radius(b, 16, 0);
    l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
}

static void apps_full_button(lv_obj_t *parent, const char *app, int x, int y)
{
    /* Launches the real .fse program via the old GUI path. */
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_t *l;
    lv_obj_set_size(b, 220, 44);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x107C10), 0);
    lv_obj_set_style_radius(b, 20, 0);
    l = lv_label_create(b);
    lv_label_set_text(l, "FULL APP (.fse)");
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, apps_full_event, LV_EVENT_CLICKED, (void *)app);
}

static void apps_full_event(lv_event_t *e)
{
    const char *app = (const char *)lv_event_get_user_data(e);
    if (!app) return;
    lvgl_port_suspend();
    gui_open_app_public(app);
}

/* ---- Browsy ----
 * Layout from builtin-tools/browsybrowser/real_browser.cpp:
 * tab bar 52px, toolbar 58px (Back/Forward/Reload/Home + address
 * pill), bookmarks bar 40px, document area. The document text is
 * what browsy.c (OSC/apps/browsy.c) prints for a page: title,
 * readable text, [link n] lines — the real Fisix HTML parser. */
static const struct { const char *url; const char *title; const char *body; } browsy_pages[] = {
    { "browsy://newtab", "New Tab",
      "Welcome to Browsy on FisixOS.\nOpen a local page with run browsy.fse and a .html file.\nNetwork fetching is not in the .fse API yet." },
    { "browsy://welcome", "FisixOS",
      "FisixOS is a hobby OS by Asher Lagarde.\nTitle: FisixOS\n[link 1] supawebtek.weebly.com\n[link 2] github.com/AsherLagarde5/FisixOS" },
    { "browsy://start", "Start",
      "FisixOS Start page.\nTitle: Start\n[link 1] browsy://newtab\n[link 2] browsy://welcome" },
};
static int browsy_page = 0, browsy_hist = 0;
static lv_obj_t *browsy_addr = 0, *browsy_doc = 0;

/* Browsy/ReTerm/Pathify/Nano LVGL lookalike screens removed
 * 2026-12-14 (not from original sources; originals remain in
 * OSC/builtin-tools/). CliPong + NTFS screens remain. */
static void apps_clipong(void)
{
    lv_obj_t *c = apps_frame("CLIPONG  -  CLI PONG");
    apps_out_label(c, 24, 16, 1230, 480);
    apps_line("CLI PONG    You 0 : 0 CPU    First to 5");
    apps_line("Board 60x20, paddles 5 cells tall.");
    apps_line("Ball vx +/-1.00, vy 0.55. Paddle bounce: vx *= 1.04.");
    apps_line("W / Up = up 2, S / Down = down 2, Q / Esc = quit.");
    apps_line("Real-time game - tap LAUNCH to play the real .fse game.");
    apps_full_button(c, "CLIPONG", 24, 520);
}

/* ---- NTFS ----
 * Lists the first NTFS volume found on the NVMe disk at boot
 * (read-only; see ntfs_kernel.h). Full read/write is the loader
 * `ntfs` command. No keyboard typing is wired in LVGL screens,
 * so this screen is list-only. */
static void apps_ntfs(void)
{
    lv_obj_t *c = apps_frame("NTFS - WINDOWS DISK");
    const char *t = ntfs_kernel_text();
    char line[96];
    int i = 0, j;
    apps_out_label(c, 24, 24, 1232, 600);
    apps_line("Read-only listing of the NVMe disk's NTFS volume.");
    apps_line("For read/write, use the loader `ntfs` command.");
    apps_line("");
    while (t[i]) {
        j = 0;
        while (t[i] && t[i] != '\n' && j < 90) line[j++] = t[i++];
        line[j] = 0;
        if (t[i] == '\n') i++;
        apps_line(line);
    }
}

int lvgl_apps_show(const char *app)
{
    if (!app) return 0;
    if (app[0] == 'N' && app[1] == 'T') { apps_ntfs(); return 1; }
    if (app[0] == 'C' && app[1] == 'L') { apps_clipong(); return 1; }
    /* XCalc tile removed 2026-12-14: deb_gui xcalc is a
     * reimplementation, not the original Debian binary.
     * deb_gui.c itself stays for the deb bridge. */
    return 0;
}

void lvgl_apps_back(void)
{
    if (apps_start_scr) {
        lv_screen_load(apps_start_scr);
#ifdef FISIX_MOBILE
        lvgl_rebound_show();
#else
        lvgl_win8_show();
#endif
    }
}
