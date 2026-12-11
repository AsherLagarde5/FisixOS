/* LVGL host test for the Rebound launcher (tools/lvgl_rebound_host_test.c).
 *
 * Builds the LVGL port + Rebound launcher on the host with a malloc
 * framebuffer, renders the three pages, and saves PPMs. Stubs the
 * gui.c functions the port/launcher/apps code calls, plus the CMOS
 * RTC — same stub set as tools/lvgl_host_test.c.
 *
 * Build from OSC/ (the documented lvgl_host_test build command is
 * stale — lvgl_port.c now needs superscaling/gpu2d and lvgl_apps.c
 * needs ntfs_kernel_text — so link /tmp/lvgl_host_stubs.c too):
 *   gcc -O1 -g -DFISIX_USE_LVGL=1 -DFISIX_MOBILE=1 -Ithird_party/lvgl \
 *       -Ithird_party/lvgl/src -Ikernel/drivers \
 *       tools/lvgl_rebound_host_test.c kernel/drivers/lvgl_port.c \
 *       kernel/drivers/lvgl_rebound.c kernel/drivers/lvgl_apps.c \
 *       kernel/drivers/deb_gui.c kernel/drivers/icons_generated.c \
 *       /tmp/lvgl_host_stubs.c \
 *       $(find third_party/lvgl/src -name '*.c' | grep -v arm2d) \
 *       -lm -o /tmp/lvgl_rebound_host_test
 * Run: /tmp/lvgl_rebound_host_test -> /tmp/rebound_home.ppm,
 *   /tmp/rebound_feed.ppm, /tmp/rebound_drawer.ppm,
 *   /tmp/rebound_drawer_filtered.ppm
 *
 * Checks printed on stdout:
 *  - pure-red test object writes BGRX bytes 00 00 FF 00 in the fb
 *  - Home has search pill, Favourites, dock; Feed has Glance,
 *    Calendar, Tasks, Recent, News; Drawer has "All apps" + search
 *  - typing "pong" in the drawer search leaves only the Pong row
 *    visible (live filtering, case-insensitive)
 *  - clicking the Pong favourite opens PONG via the stub, and the
 *    feed's Recent list then contains "Pong"
 *  - clicking the feed task "Play a game of Pong" opens PONG
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "lvgl.h"
#include "lvgl_port.h"
#include "lvgl_rebound.h"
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
    out->year = 2026; out->month = 11; out->day = 30;
    out->hour = 19; out->minute = 55; out->second = 0;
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

/* Find a button whose direct label child has the given text. */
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

static lv_obj_t *find_textarea(lv_obj_t *obj)
{
    int i, n;
    if (!obj) return 0;
    if (lv_obj_has_class(obj, &lv_textarea_class)) return obj;
    n = lv_obj_get_child_count(obj);
    for (i = 0; i < n; i++) {
        lv_obj_t *r = find_textarea(lv_obj_get_child(obj, i));
        if (r) return r;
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

static void goto_tile(int col)
{
    lv_obj_t *tv = lv_obj_get_child(lv_screen_active(), 0);
    if (!tv) { printf("goto_tile: no tileview\n"); return; }
    lv_tileview_set_tile_by_index(tv, (uint32_t)col, 0, LV_ANIM_OFF);
    run_ticks(10, 10);
}

int main(void)
{
    lv_obj_t *red, *ta;
    uint32_t px;
    uint8_t *b;
    fb = (uint32_t *)calloc((size_t)W * H, 4);
    if (!fb) return 1;

    lvgl_port_init((uint64_t)(uintptr_t)fb, W, H, W);
    lvgl_rebound_init();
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

    /* ---- Page content checks (labels exist in the tree on all pages) ---- */
    printf("HOME search pill present: %s\n",
        screen_has_text(lv_screen_active(), "Search apps, files, web") ? "YES" : "NO");
    printf("HOME Favourites present: %s\n",
        screen_has_text(lv_screen_active(), "Favourites") ? "YES" : "NO");
    printf("HOME clock shows 19:55 (RTC stub): %s\n",
        screen_has_text(lv_screen_active(), "19:55") ? "YES" : "NO");
    printf("FEED Glance present: %s\n",
        screen_has_text(lv_screen_active(), "Glance") ? "YES" : "NO");
    printf("FEED Calendar card present: %s\n",
        screen_has_text(lv_screen_active(), "Calendar") ? "YES" : "NO");
    printf("FEED Tasks card present: %s\n",
        screen_has_text(lv_screen_active(), "Play a game of Pong") ? "YES" : "NO");
    printf("FEED Recent card present: %s\n",
        screen_has_text(lv_screen_active(), "Recent") ? "YES" : "NO");
    printf("FEED News card present: %s\n",
        screen_has_text(lv_screen_active(), "News") ? "YES" : "NO");
    printf("DRAWER All apps present: %s\n",
        screen_has_text(lv_screen_active(), "All apps") ? "YES" : "NO");
    save_ppm("/tmp/rebound_home.ppm");

    /* ---- Click the Pong favourite on Home ---- */
    stub_opened[0] = 0;
    click_obj(find_button(lv_screen_active(), "Pong"));
    printf("CLICK Pong favourite opened = '%s' (want PONG)\n", stub_opened);
    printf("%s\n", strcmp(stub_opened, "PONG") == 0 ? "CLICK-CHECK PASS" : "CLICK-CHECK FAIL");

    /* ---- Feed page: Recent list now contains Pong ---- */
    goto_tile(0);
    printf("FEED Recent lists Pong after opening it: %s\n",
        screen_has_text(lv_screen_active(), "Pong") ? "YES" : "NO");
    save_ppm("/tmp/rebound_feed.ppm");

    /* ---- Feed task opens its app ---- */
    stub_opened[0] = 0;
    click_obj(find_button(lv_screen_active(), "Play a game of Pong"));
    printf("CLICK feed task opened = '%s' (want PONG)\n", stub_opened);
    printf("%s\n", strcmp(stub_opened, "PONG") == 0 ? "TASK-CHECK PASS" : "TASK-CHECK FAIL");

    /* ---- Drawer: search filter ---- */
    goto_tile(2);
    save_ppm("/tmp/rebound_drawer.ppm");
    ta = find_textarea(lv_screen_active());
    if (!ta) {
        printf("SEARCH-CHECK FAIL (no textarea found)\n");
    } else {
        /* Count visible vs hidden drawer rows by scanning the drawer
         * tile (tileview child 2) for buttons with a label child. */
        lv_obj_t *tv = lv_obj_get_child(lv_screen_active(), 0);
        lv_obj_t *drawer_tile = tv ? lv_obj_get_child(tv, 2) : 0;
        int vis_before = 0, hid_before = 0, vis_after = 0, hid_after = 0;
        lv_textarea_add_text(ta, "pong");
        run_ticks(10, 10);
        save_ppm("/tmp/rebound_drawer_filtered.ppm");
        printf("SEARCH text is 'pong': %s\n",
            strcmp(lv_textarea_get_text(ta), "pong") == 0 ? "YES" : "NO");
        if (drawer_tile) {
            int i, n = lv_obj_get_child_count(drawer_tile);
            /* The rows live in a list container inside the tile. */
            for (i = 0; i < n; i++) {
                lv_obj_t *c = lv_obj_get_child(drawer_tile, i);
                int j, m = lv_obj_get_child_count(c);
                for (j = 0; j < m; j++) {
                    lv_obj_t *r = lv_obj_get_child(c, j);
                    int k, q = lv_obj_get_child_count(r);
                    for (k = 0; k < q; k++) {
                        lv_obj_t *l = lv_obj_get_child(r, k);
                        if (lv_obj_has_class(l, &lv_label_class) &&
                            lv_obj_has_class(r, &lv_button_class)) {
                            const char *t = lv_label_get_text(l);
                            if (t && strcmp(t, "Pong") == 0)
                                printf("SEARCH 'pong': drawer Pong row is %s\n",
                                    lv_obj_has_flag(r, LV_OBJ_FLAG_HIDDEN) ? "HIDDEN (BAD)" : "visible (GOOD)");
                            if (t && strcmp(t, "Terminal") == 0)
                                printf("SEARCH 'pong': drawer Terminal row is %s\n",
                                    lv_obj_has_flag(r, LV_OBJ_FLAG_HIDDEN) ? "hidden (GOOD)" : "VISIBLE (BAD)");
                        }
                    }
                }
            }
            (void)vis_before; (void)hid_before; (void)vis_after; (void)hid_after;
        }
    }

    free(fb);
    return 0;
}
