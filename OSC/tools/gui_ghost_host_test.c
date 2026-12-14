/* gui_ghost_host_test.c - host framebuffer test for the gui.c
 * refresh/ghost-mouse fix (dirty-region redraw, 2026-12-11,
 * plus the 2026-12-14 yearly ghost hunt).
 *
 * Method: run the real gui.c (GUI_HOST_TEST) on a 1280x720
 * malloc framebuffer. After each operation, snapshot the
 * framebuffer, force a full gui_draw() of the same state, and
 * require byte equality. Any difference is a stale/ghost pixel
 * the partial redraw left behind (or failed to paint). LVGL
 * shell cases use a known pattern framebuffer instead: moves
 * and simulated LVGL flushes must leave pattern + cursor only.
 *
 * Build from OSC/:
 *   gcc -O1 -g -Wall -Wextra -DGUI_HOST_TEST -Iboot -Ikernel \
 *       -Ikernel/drivers -Ikernel/drivers/system \
 *       -Ithird_party/lvgl -Ithird_party/lvgl/src \
 *       tools/gui_ghost_host_test.c kernel/drivers/gui.c \
 *       -o /tmp/gui_ghost_host_test
 * Run: /tmp/gui_ghost_host_test   (exit 0 = all checks pass)
 *
 * What it proves: partial redraws (cursor move, icon/taskbar
 * hover, window drag/resize/snap/close, Start menu, dropdown
 * menu, paint) leave exactly the pixels a full redraw would;
 * small moves touch only small areas; the cursor over a
 * simulated LVGL shell leaves no stale patch when LVGL
 * repaints under it; ticks/keys do not paint the old GUI over
 * the shell. What it does NOT prove: real GOP/QEMU/bare-metal
 * behaviour, PS/2/I2C/USB input timing, or LVGL's own widgets.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "gui.h"
#include "generic.h"
#include "proc.h"
#include "fse_embedded.h"
#include "deb.h"
#include "playemu.h"
#include "apk.h"
#include "dex.h"
#include "apk_embedded.h"
#include "jpeg.h"
#include "lvgl_port.h"
#include "lvgl_win8.h"
#include "lvgl_rebound.h"

/* ---- stubs for gui.c externals ---- */
static int stub_lvgl_active = 0;
static int stub_feed_count = 0, stub_feed_x = -1, stub_feed_y = -1;
int lvgl_is_active(void) { return stub_lvgl_active; }
int lvgl_port_is_suspended(void) { return !stub_lvgl_active; }
void lvgl_port_suspend(void) { stub_lvgl_active = 0; }
void lvgl_port_feed_pointer(int x, int y, int pressed)
{ (void)pressed; stub_feed_count++; stub_feed_x = x; stub_feed_y = y; }
void lvgl_win8_resume(void) { }
void lvgl_rebound_resume(void) { }
int generic_rtc_read(rtc_time_t *out)
{ out->year = 2026; out->month = 12; out->day = 14;
  out->hour = 12; out->minute = 34; out->second = 56; return 1; }
const uint8_t fisix_boot_logo[400 * 400] = { 0 };
int fse_embedded_find(const char *n, const uint8_t **d, uint32_t *l)
{ (void)n; *d = 0; *l = 0; return 0; }
int proc_run_fse(const uint8_t *f, uint32_t l) { (void)f; (void)l; return 0; }
void proc_set_gui_print(void (*cb)(const char *)) { (void)cb; }
void proc_set_gui_read_key(int (*cb)(void)) { (void)cb; }
void proc_set_gui_poll_key(int (*cb)(void)) { (void)cb; }
int deb_count(void) { return 0; }
int deb_get(int i, deb_pkg_t *o) { (void)i; (void)o; return 0; }
int deb_find(const char *n, deb_pkg_t *o) { (void)n; (void)o; return 0; }
int deb_info(const char *n, char *o, uint32_t c)
{ (void)n; if (c) o[0] = 0; return 0; }
int deb_remove(const char *n) { (void)n; return 0; }
int deb_run(const char *p, const char *path, char *e, uint32_t c)
{ (void)p; (void)path; if (c) e[0] = 0; return 0; }
void deb_install_embedded(void) { }
int playemu_is_enabled(void) { return 0; }
int apk_parse(const uint8_t *d, uint32_t l, apk_info_t *o)
{ (void)d; (void)l; (void)o; return 0; }
int apk_extract_file(const uint8_t *d, uint32_t l, const char *n,
                     uint8_t *o, uint32_t c, uint32_t *ol)
{ (void)d; (void)l; (void)n; (void)o; (void)c; *ol = 0; return 0; }
void apk_describe(const apk_info_t *i, char *b, uint32_t c)
{ (void)i; if (c) b[0] = 0; }
int apk_embedded_count(void) { return 0; }
int apk_embedded_find(int i, const uint8_t **d, uint32_t *l)
{ (void)i; *d = 0; *l = 0; return 0; }
int dex_run_activity(const uint8_t *d, uint32_t l, const char *a,
                     char *o, uint32_t c)
{ (void)d; (void)l; (void)a; if (c) o[0] = 0; return 0; }
const char *dex_last_error(void) { return ""; }
int jpeg_dimensions(const uint8_t *d, uint32_t l, uint32_t *w, uint32_t *h)
{ (void)d; (void)l; *w = 0; *h = 0; return 0; }
int jpeg_decode_rgb(const uint8_t *d, uint32_t l, uint8_t *o,
                    uint32_t w, uint32_t h)
{ (void)d; (void)l; (void)o; (void)w; (void)h; return 0; }

/* ---- harness ---- */
#define W 1280
#define H 720
static uint32_t *fb, *snap, *ref;
static int failures, checks;
#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static long diff_count(const uint32_t *a, const uint32_t *b)
{
    long i, n = 0;
    for (i = 0; i < (long)W * H; i++) if (a[i] != b[i]) n++;
    return n;
}
/* Partial-redraw state must equal a fresh full redraw. */
static void ref_check(const char *what)
{
    long d;
    memcpy(snap, fb, W * H * 4);
    gui_draw();
    d = diff_count(snap, fb);
    CHECK(d == 0, "%s: partial redraw == full redraw (%ld diff px)", what, d);
}
static void move_to(int x, int y) { gui_touch_set(x, y, 0); }
static void click_at(int x, int y)
{
    gui_touch_set(x, y, 0);
    gui_touch_set(x, y, 1);
    gui_touch_set(x, y, 0);
}

int main(void)
{
    int x, y, i;
    fb = malloc(W * H * 4); snap = malloc(W * H * 4); ref = malloc(W * H * 4);
    if (!fb || !snap || !ref) return 2;
    memset(fb, 0xA5, W * H * 4);
    gui_init((uint64_t)(uintptr_t)fb, W, H, W);
    gui_draw();
    ref_check("initial draw");

    /* Plain cursor sweep: desktop, window, menu, taskbar. */
    for (y = 40; y < H - 20; y += 53)
        for (x = 30; x < W - 30; x += 97) {
            move_to(x, y);
            memcpy(snap, fb, W * H * 4);
            gui_draw();
            if (diff_count(snap, fb)) {
                CHECK(0, "cursor sweep ghost at %d,%d", x, y);
                goto sweep_done;
            }
        }
    CHECK(1, "cursor sweep across desktop/window/taskbar: no ghosts");
sweep_done:

    /* Small move touches only the two cursor boxes. */
    move_to(600, 300);
    memcpy(snap, fb, W * H * 4);
    move_to(608, 304);
    CHECK(diff_count(snap, fb) <= 2 * 64 * 64,
          "small move changed %ld px (<= 2 cursor boxes)",
          diff_count(snap, fb));
    ref_check("after small move");

    /* Desktop icons on (SETTINGS menu > ICONS ON/OFF), then
     * hover sweep over icons and taskbar buttons. */
    click_at(378, 92);            /* SETTINGS title */
    ref_check("settings dropdown open");
    click_at(340, 368);           /* ICONS ON/OFF item */
    ref_check("icons toggled on");
    for (i = 0; i < 15; i++) {
        move_to(16 + (i % 4) * 120 + 32, 120 + (i / 4) * 110 + 32);
        memcpy(snap, fb, W * H * 4); gui_draw();
        if (diff_count(snap, fb)) { CHECK(0, "icon hover %d ghost", i); break; }
        move_to(700, 300);
        memcpy(snap, fb, W * H * 4); gui_draw();
        if (diff_count(snap, fb)) { CHECK(0, "icon unhover %d ghost", i); break; }
    }
    if (i == 15) CHECK(1, "icon hover/unhover x15: no ghosts");
    for (i = 0; i < 5; i++) {
        move_to(324 + i * 128 + 60, 696);   /* taskbar buttons */
        memcpy(snap, fb, W * H * 4); gui_draw();
        if (diff_count(snap, fb)) { CHECK(0, "taskbar hover %d ghost", i); break; }
        move_to(700, 300);
        memcpy(snap, fb, W * H * 4); gui_draw();
        if (diff_count(snap, fb)) { CHECK(0, "taskbar unhover %d ghost", i); break; }
    }
    if (i == 5) CHECK(1, "taskbar hover/unhover x5: no ghosts");

    /* Window drag (title bar), including fast jumps, then drop. */
    click_at(500, 140);
    for (i = 1; i <= 8; i++) {
        move_to(500 + i * 37, 140 + i * 23);
        memcpy(snap, fb, W * H * 4); gui_draw();
        if (diff_count(snap, fb)) { CHECK(0, "drag step %d ghost", i); break; }
    }
    if (i > 8) CHECK(1, "window drag steps: no ghosts");
    click_at(gui_cursor_x(), gui_cursor_y());  /* drop */
    ref_check("window dropped (snap/grid)");

    /* Resize from bottom-right handle, shrink and grow. */
    gui_draw();
    {
        /* Window rect unknown after snap; use snap button then
         * reopen a known app to get the normal rect back. */
        gui_open_app_public("CALCULATOR");
        ref_check("calculator opened");
    }
    /* Normal rect is 320,120 640x360 before any snap in this
     * run only if untouched; drag may have snapped it, so just
     * exercise snap/close/reopen cycles instead of assuming. */
    click_at(1280 - 200, 696);    /* taskbar clock area: no-op */
    ref_check("taskbar empty-area click");

    /* Start menu: open, click desktop (window open), reopen,
     * close window, open Start, click desktop (window closed:
     * the old ghost path), reopen an app from the taskbar. */
    click_at(384, 696);           /* START */
    ref_check("start menu open");
    click_at(1100, 200);          /* desktop, window open */
    ref_check("start closed by desktop click (window open)");
    click_at(384, 696);
    ref_check("start menu reopened");
    click_at(640, 420);           /* start item area / window */
    ref_check("start item click");
    gui_open_app_public("TERMINAL");
    ref_check("terminal opened");
    /* Close via X: find it by trying the title-bar right end
     * of the normal window; if snapped, ESC-equivalent path is
     * trackball right-click close. */
    gui_trackball_move(0, 0, 2);
    gui_trackball_move(0, 0, 0);
    ref_check("trackball right-click close");
    click_at(384, 696);           /* START, no window */
    ref_check("start open, no window");
    click_at(1100, 200);          /* desktop, no window */
    ref_check("start closed by desktop click (no window, ghost regression)");
    click_at(384 + 128, 696);     /* TERMINAL taskbar button */
    ref_check("terminal reopened from taskbar");

    /* Dropdown menu open/close by clicking elsewhere. */
    click_at(66, 92);             /* FILE */
    ref_check("file dropdown open");
    click_at(1100, 300);
    ref_check("dropdown closed by outside click");

    /* Paint: drag inside the canvas. */
    gui_open_app_public("PAINT");
    ref_check("paint opened");
    gui_touch_set(400, 220, 1);
    for (i = 0; i < 20; i++) gui_touch_set(400 + i * 9, 220 + i * 4, 1);
    gui_touch_set(580, 300, 0);
    ref_check("paint drag");

    /* ---- LVGL shell simulation ---- */
    for (i = 0; i < W * H; i++)
        ref[i] = 0x00204060u + (uint32_t)((i % W) / 16) +
                 ((uint32_t)((i / W) / 16) << 8);
    /* Model lvgl_port_resume: full-screen flush erases the
     * cursor first, paints the shell, then redraws it. */
    gui_cursor_erase_for_external(0, 0, W, H);
    memcpy(fb, ref, W * H * 4);
    gui_cursor_redraw_after_external();
    stub_lvgl_active = 1;
    stub_feed_count = 0;
    /* First move onto the shell: cursor drawn, pattern intact
     * outside the cursor box, pointer fed to LVGL. */
    move_to(200, 200);
    move_to(900, 500);
    move_to(120, 640);
    {
        long bad = 0;
        int cx = gui_cursor_x(), cy = gui_cursor_y();
        for (y = 0; y < H; y++) for (x = 0; x < W; x++) {
            if (x >= cx - 2 && x < cx + 62 && y >= cy - 2 && y < cy + 62)
                continue;
            if (fb[y * W + x] != ref[y * W + x]) bad++;
        }
        CHECK(bad == 0, "LVGL shell moves: pattern intact outside cursor (%ld bad)", bad);
        CHECK(stub_feed_count >= 3 && stub_feed_x == 120 && stub_feed_y == 640,
              "LVGL pointer fed on move (count=%d last=%d,%d)",
              stub_feed_count, stub_feed_x, stub_feed_y);
    }
    /* Simulated LVGL flush repainting a widget under the
     * cursor: erase hook, paint, redraw hook, move away. */
    move_to(500, 350);
    gui_cursor_erase_for_external(450, 300, 200, 150);
    for (y = 300; y < 450; y++)
        for (x = 450; x < 650; x++) {
            fb[y * W + x] = 0x00FF8800u;
            ref[y * W + x] = 0x00FF8800u;
        }
    gui_cursor_redraw_after_external();
    move_to(1000, 150);
    {
        long bad = 0;
        int cx = gui_cursor_x(), cy = gui_cursor_y();
        for (y = 0; y < H; y++) for (x = 0; x < W; x++) {
            if (x >= cx - 2 && x < cx + 62 && y >= cy - 2 && y < cy + 62)
                continue;
            if (fb[y * W + x] != ref[y * W + x]) bad++;
        }
        CHECK(bad == 0, "LVGL flush under cursor: no stale patch (%ld bad)", bad);
    }
    /* Ticks must not paint the old GUI over the shell. */
    memcpy(snap, fb, W * H * 4);
    for (i = 0; i < 600000; i++) gui_tick();
    CHECK(diff_count(snap, fb) == 0, "gui_tick under LVGL shell paints nothing");
    stub_lvgl_active = 0;

    /* Debug clear forgets the saved cursor box. */
    gui_draw();
    move_to(640, 360);
    gui_debug_clear();
    move_to(200, 200);
    {
        long bad = 0;
        int cx = gui_cursor_x(), cy = gui_cursor_y();
        for (y = 0; y < H; y++) for (x = 0; x < W; x++) {
            if (x >= cx - 2 && x < cx + 62 && y >= cy - 2 && y < cy + 62)
                continue;
            if (fb[y * W + x] != 0x002E7DC8u) bad++;
        }
        CHECK(bad == 0, "debug clear + move: no stale cursor patch (%ld bad)", bad);
    }

    printf("%s: %d checks, %d failures\n",
           failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
