/* LVGL host test for FisixOS (like GUI_HOST_TEST in gui.c).
 *
 * Builds the LVGL port + Win8 Start screen + app screens on the host
 * with a malloc framebuffer, renders them, and saves PPMs. Stubs the
 * gui.c functions the port/win8/apps code calls, plus the CMOS RTC.
 *
 * Build from OSC/:
 *   gcc -O1 -g -DFISIX_USE_LVGL=1 -Ithird_party/lvgl -Ithird_party/lvgl/src \
 *       -Ikernel/drivers tools/lvgl_host_test.c kernel/drivers/lvgl_port.c \
 *       kernel/drivers/lvgl_win8.c kernel/drivers/lvgl_apps.c \
 *       kernel/drivers/deb_gui.c \
 *       kernel/drivers/icons_generated.c \
 *       $(find third_party/lvgl/src -name '*.c' | grep -v arm2d) \
 *       -lm -o /tmp/lvgl_host_test
 * Run: /tmp/lvgl_host_test  ->  /tmp/lvgl_win8_icons.ppm,
 *   /tmp/lvgl_browsy.ppm, /tmp/lvgl_reterm.ppm,
 *   /tmp/lvgl_pathify.ppm, /tmp/lvgl_z.ppm, /tmp/lvgl_xcalc.ppm
 *
 * Checks printed on stdout:
 *  - pure-red test object writes BGRX bytes 00 00 FF 00 in the fb
 *  - a simulated click on the Terminal tile opens TERMINAL via the stub
 *  - the Terminal tile icon area contains white glyph pixels (icon
 *    actually rendered, not a blank tile)
 *  - Browsy / ReTerm / Pathify / Z app screens render, and their
 *    buttons really work: ReTerm HELP prints the help text,
 *    Pathify ADD adds SYSTEM/TOOLS to the list, Z BURN prints hello
 *  - XCALC (Debian GUI bridge, deb_gui.c): registry accepts
 *    x11-apps ./usr/bin/xcalc and rejects hello; clicking
 *    2 + 3 = shows 5; keys 7 * 8 = show 56; 1.5 + 2.25 = shows
 *    3.75; 5 / 0 = shows Error; C clears to 0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "lvgl.h"
#include "lvgl_port.h"
#include "lvgl_win8.h"
#include "lvgl_apps.h"
#include "deb_gui.h"
#include "generic.h"

/* ---- stubs for gui.c ---- */
static int stub_mx = 640, stub_my = 360, stub_down = 0;
static char stub_opened[64] = "";
int gui_cursor_x(void) { return stub_mx; }
int gui_cursor_y(void) { return stub_my; }
int gui_pointer_down(void) { return stub_down; }
void gui_open_app_public(const char *name)
{
    if (name) { strncpy(stub_opened, name, sizeof(stub_opened) - 1); stub_opened[sizeof(stub_opened) - 1] = 0; }
    printf("STUB gui_open_app_public(%s)\n", name ? name : "(null)");
}
/* ---- stub for the CMOS RTC (generic.h) ---- */
int generic_rtc_read(rtc_time_t *out)
{
    if (!out) return 0;
    out->year = 2026; out->month = 11; out->day = 10;
    out->hour = 10; out->minute = 30; out->second = 0;
    return 1;
}

#define W 1280
#define H 720
static uint32_t *fb;

static void save_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    int x, y;
    if (!f) { printf("cannot open %s\n", path); return; }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            uint32_t p = fb[(uint32_t)y * W + (uint32_t)x];
            uint8_t px[3] = { (uint8_t)((p >> 16) & 255), (uint8_t)((p >> 8) & 255), (uint8_t)(p & 255) };
            fwrite(px, 1, 3, f);
        }
    fclose(f);
    printf("saved %s\n", path);
}

static void run_ticks(int n, int ms)
{
    int i;
    for (i = 0; i < n; i++) { lv_tick_inc(ms); lv_timer_handler(); }
}

/* Find a button whose first label child has the given text, anywhere
 * under obj (recursive). Returns the button or NULL. */
static lv_obj_t *find_button(lv_obj_t *obj, const char *text)
{
    int i, n;
    if (!obj || !text) return 0;
    n = lv_obj_get_child_count(obj);
    for (i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(obj, i);
        int j, m = lv_obj_get_child_count(c);
        for (j = 0; j < m; j++) {
            lv_obj_t *l = lv_obj_get_child(c, j);
            if (lv_obj_has_class(l, &lv_label_class)) {
                const char *t = lv_label_get_text(l);
                if (t && strcmp(t, text) == 0 && lv_obj_has_class(c, &lv_button_class))
                    return c;
            }
        }
        { lv_obj_t *r = find_button(c, text); if (r) return r; }
    }
    return 0;
}

static void click_obj(lv_obj_t *o)
{
    lv_area_t a;
    int32_t x, y;
    if (!o) { printf("click_obj: NULL\n"); return; }
    lv_obj_get_coords(o, &a);
    x = (a.x1 + a.x2) / 2; y = (a.y1 + a.y2) / 2;
    stub_mx = x; stub_my = y;
    lvgl_port_feed_pointer(x, y, 1);
    run_ticks(5, 10);
    lvgl_port_feed_pointer(x, y, 0);
    run_ticks(5, 10);
}

/* Does the framebuffer text anywhere contain needle? LVGL renders
 * text as pixels, so instead we check the screen's label objects. */
static int screen_has_text(lv_obj_t *obj, const char *needle)
{
    int i, n;
    if (!obj || !needle) return 0;
    if (lv_obj_has_class(obj, &lv_label_class) || lv_obj_has_class(obj, &lv_textarea_class)) {
        const char *t = lv_obj_has_class(obj, &lv_label_class)
            ? lv_label_get_text(obj) : lv_textarea_get_text(obj);
        if (t && strstr(t, needle)) return 1;
    }
    n = lv_obj_get_child_count(obj);
    for (i = 0; i < n; i++)
        if (screen_has_text(lv_obj_get_child(obj, i), needle)) return 1;
    return 0;
}

int main(void)
{
    lv_obj_t *red, *scr, *tv, *tile0;
    uint32_t px;
    uint8_t *b;
    int cx, cy, i, found = 0, white = 0, x, y;
    fb = (uint32_t *)calloc((size_t)W * H, 4);
    if (!fb) return 1;

    lvgl_port_init((uint64_t)(uintptr_t)fb, W, H, W);
    lvgl_win8_init();
    run_ticks(10, 10);

    /* Pure-red test object at a known spot. */
    red = lv_obj_create(lv_screen_active());
    lv_obj_set_size(red, 40, 40);
    lv_obj_set_pos(red, W - 60, H - 120);
    lv_obj_set_style_bg_color(red, lv_color_make(255, 0, 0), 0);
    lv_obj_set_style_bg_opa(red, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(red, 0, 0);
    lv_obj_set_style_radius(red, 0, 0);
    run_ticks(10, 10);

    px = fb[(uint32_t)(H - 100) * W + (uint32_t)(W - 40)];
    b = (uint8_t *)&px;
    printf("RED-PIXEL bytes B,G,R,X = %02X %02X %02X %02X (want 00 00 FF 00)\n", b[0], b[1], b[2], b[3]);
    printf("%s\n", (b[0] == 0x00 && b[1] == 0x00 && b[2] == 0xFF && b[3] == 0x00)
        ? "RED-CHECK PASS" : "RED-CHECK FAIL");

    /* Icon check: the Terminal tile is the wide tile at top-left.
     * Its icon is a 64x64 white glyph at tile+12,+34. Count
     * near-white pixels in that rect — a blank tile would have 0. */
    scr = lv_screen_active();
    tv = lv_obj_get_child(scr, 0);
    tile0 = tv ? lv_obj_get_child(tv, 0) : 0;
    if (tile0) {
        for (i = 0; i < lv_obj_get_child_count(tile0); i++) {
            lv_obj_t *c = lv_obj_get_child(tile0, i);
            if (lv_obj_has_class(c, &lv_button_class)) {
                lv_area_t a;
                lv_obj_get_coords(c, &a);
                /* icon rect: button origin + 12,+34, 64x64 */
                for (y = a.y1 + 34; y < a.y1 + 98; y++)
                    for (x = a.x1 + 12; x < a.x1 + 76; x++) {
                        uint32_t p = fb[(uint32_t)y * W + (uint32_t)x];
                        int r = (p >> 16) & 255, g = (p >> 8) & 255, bl = p & 255;
                        if (r > 200 && g > 200 && bl > 200) white++;
                    }
                cx = (a.x1 + a.x2) / 2; cy = (a.y1 + a.y2) / 2;
                found = 1;
                break;
            }
        }
    }
    printf("ICON-WHITE-PIXELS in Terminal tile icon rect = %d\n", white);
    printf("%s\n", white > 50 ? "ICON-CHECK PASS" : "ICON-CHECK FAIL");

    /* Simulated click on the Terminal tile (not an LVGL app screen,
     * so it falls through to gui_open_app_public). */
    if (found) {
        lvgl_port_feed_pointer(cx, cy, 1);
        run_ticks(5, 10);
        lvgl_port_feed_pointer(cx, cy, 0);
        run_ticks(5, 10);
        printf("CLICK-OPENED = '%s' (want TERMINAL)\n", stub_opened);
        printf("%s\n", strcmp(stub_opened, "TERMINAL") == 0 ? "CLICK-CHECK PASS" : "CLICK-CHECK FAIL");
    } else {
        printf("CLICK-CHECK FAIL (Terminal tile not found)\n");
    }
    save_ppm("/tmp/lvgl_win8_icons.ppm");

    /* ---- Real app screens ---- */
    printf("lvgl_apps_show(BROWSY) = %d (want 1)\n", lvgl_apps_show("BROWSY"));
    run_ticks(10, 10);
    printf("BROWSY-SCREEN has address browsy://newtab: %s\n",
        screen_has_text(lv_screen_active(), "browsy://newtab") ? "YES" : "NO");
    save_ppm("/tmp/lvgl_browsy.ppm");
    lvgl_apps_back();
    run_ticks(5, 10);

    printf("lvgl_apps_show(RETERM) = %d (want 1)\n", lvgl_apps_show("RETERM"));
    run_ticks(10, 10);
    click_obj(find_button(lv_screen_active(), "HELP"));
    printf("RETERM HELP printed: %s\n",
        screen_has_text(lv_screen_active(), "DOSIFY for FisixOS") ? "YES" : "NO");
    click_obj(find_button(lv_screen_active(), "DATE"));
    printf("RETERM DATE printed 2026-11-10: %s\n",
        screen_has_text(lv_screen_active(), "2026-11-10") ? "YES" : "NO");
    save_ppm("/tmp/lvgl_reterm.ppm");
    lvgl_apps_back();
    run_ticks(5, 10);

    printf("lvgl_apps_show(PATHIFY) = %d (want 1)\n", lvgl_apps_show("PATHIFY"));
    run_ticks(10, 10);
    click_obj(find_button(lv_screen_active(), "ADD"));
    printf("PATHIFY ADD added SYSTEM/TOOLS: %s\n",
        screen_has_text(lv_screen_active(), "SYSTEM/TOOLS") ? "YES" : "NO");
    save_ppm("/tmp/lvgl_pathify.ppm");
    lvgl_apps_back();
    run_ticks(5, 10);

    printf("lvgl_apps_show(Z) = %d (want 1)\n", lvgl_apps_show("Z"));
    run_ticks(10, 10);
    click_obj(find_button(lv_screen_active(), "BURN"));
    printf("Z BURN printed hello/world: %s\n",
        screen_has_text(lv_screen_active(), "hello") ? "YES" : "NO");
    save_ppm("/tmp/lvgl_z.ppm");
    lvgl_apps_back();
    run_ticks(5, 10);

    printf("lvgl_apps_show(NANO) = %d (want 1)\n", lvgl_apps_show("NANO"));
    run_ticks(10, 10);
    printf("NANO textarea has Fisix Nano text: %s\n",
        screen_has_text(lv_screen_active(), "Fisix Nano") ? "YES" : "NO");
    save_ppm("/tmp/lvgl_nano.ppm");
    lvgl_apps_back();
    run_ticks(5, 10);

    /* ---- XCALC: Debian GUI app bridge (deb_gui.c) ---- */
    {
        char disp[64];
        const char *keys;
        printf("BRIDGE x11-apps ./usr/bin/xcalc = %d (want 1)\n",
            deb_gui_is_bridged("x11-apps", "./usr/bin/xcalc"));
        printf("BRIDGE x11-apps /usr/bin/xcalc = %d (want 1)\n",
            deb_gui_is_bridged("x11-apps", "/usr/bin/xcalc"));
        printf("BRIDGE hello ./usr/bin/hello = %d (want 0)\n",
            deb_gui_is_bridged("hello", "./usr/bin/hello"));
        printf("lvgl_apps_show(XCALC) = %d (want 1)\n", lvgl_apps_show("XCALC"));
        run_ticks(10, 10);
        deb_gui_display_text(disp, sizeof(disp));
        printf("XCALC initial display = '%s' (want '0')\n", disp);
        click_obj(find_button(lv_screen_active(), "2"));
        click_obj(find_button(lv_screen_active(), "+"));
        click_obj(find_button(lv_screen_active(), "3"));
        click_obj(find_button(lv_screen_active(), "="));
        deb_gui_display_text(disp, sizeof(disp));
        printf("XCALC click 2+3= display = '%s' (want '5')\n", disp);
        printf("%s\n", strcmp(disp, "5") == 0 ? "XCALC-CLICK PASS" : "XCALC-CLICK FAIL");
        save_ppm("/tmp/lvgl_xcalc.ppm");
        click_obj(find_button(lv_screen_active(), "C"));
        deb_gui_display_text(disp, sizeof(disp));
        printf("XCALC after C display = '%s' (want '0')\n", disp);
        /* Key input path (deb_gui_feed_key): 7*8= -> 56. */
        keys = "7*8=";
        while (*keys) { deb_gui_feed_key(*keys++); run_ticks(2, 10); }
        deb_gui_display_text(disp, sizeof(disp));
        printf("XCALC keys 7*8= display = '%s' (want '56')\n", disp);
        printf("%s\n", strcmp(disp, "56") == 0 ? "XCALC-KEY PASS" : "XCALC-KEY FAIL");
        keys = "1.5+2.25=";
        while (*keys) { deb_gui_feed_key(*keys++); run_ticks(2, 10); }
        deb_gui_display_text(disp, sizeof(disp));
        printf("XCALC keys 1.5+2.25= display = '%s' (want '3.75')\n", disp);
        printf("%s\n", strcmp(disp, "3.75") == 0 ? "XCALC-DECIMAL PASS" : "XCALC-DECIMAL FAIL");
        keys = "5/0=";
        while (*keys) { deb_gui_feed_key(*keys++); run_ticks(2, 10); }
        deb_gui_display_text(disp, sizeof(disp));
        printf("XCALC keys 5/0= display = '%s' (want 'Error')\n", disp);
        printf("%s\n", strcmp(disp, "Error") == 0 ? "XCALC-DIV0 PASS" : "XCALC-DIV0 FAIL");
        deb_gui_feed_key('C');
        run_ticks(2, 10);
        deb_gui_display_text(disp, sizeof(disp));
        printf("XCALC after key C display = '%s' (want '0')\n", disp);
        click_obj(find_button(lv_screen_active(), "< BACK"));
        run_ticks(5, 10);
        printf("XCALC BACK returns to Start screen: %s\n",
            screen_has_text(lv_screen_active(), "FISIXOS  -  START") ? "YES" : "NO");
    }

    free(fb);
    return 0;
}
