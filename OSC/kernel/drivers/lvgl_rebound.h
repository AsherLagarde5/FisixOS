/* Rebound OS launcher, built on LVGL — see lvgl_rebound.h.
 *
 * Microsoft Launcher-like home screen, written from scratch for
 * FisixOS/Rebound with FisixOS's own look. No Microsoft code,
 * assets, logos or branding are used here: only the behaviour
 * and layout idea (home screen + left-swipe feed + app drawer
 * with search + dock), restyled in the Rebound palette.
 *
 * Layout (logical 1280x720 while Super Scaling is on; the flush
 * scales it to the native GOP resolution, up to 32K):
 *  - Three pages in a tileview, starting on Home:
 *      Feed (swipe right) | Home | All Apps drawer (swipe left)
 *  - Home: search pill on top (tap it to open the drawer with
 *    the keyboard up), a clock/date widget, a weather card,
 *    favourite apps, and a dock along the bottom.
 *  - Feed ("Glance"): calendar card (real date from the CMOS
 *    RTC), tasks (each one opens the app it names), recent apps
 *    (the last three apps actually opened, in memory), and a
 *    news card.
 *  - Drawer: alphabetical list of every app, with a search box
 *    and an on-screen keyboard that filters the list as you
 *    type (real filtering, case-insensitive substring).
 *
 * 60fps note: same approach as the GNOME shell — flat colours,
 * small shadows, one 1-second clock timer that only rewrites
 * labels when the minute changed. That keeps 60fps possible
 * where the hardware allows it; it does NOT prove 4K 60fps.
 *
 * Wired vs stubbed (honest):
 *  - WIRED: every app press shows a toast, records the app in
 *    the feed's Recent list, and opens it through the existing
 *    FisixOS path (lvgl_apps_show first, otherwise suspend LVGL
 *    and gui_open_app_public). Feed tasks open their app. The
 *    drawer search filters live. The clock/date read the real
 *    CMOS RTC; if the RTC cannot be read they show "REBOUND".
 *  - STUBBED: weather has no data source (FisixOS has no
 *    weather service; the card says so); calendar has no event
 *    backend, so it only shows today's date and says no events
 *    are connected; news has no feed and says it needs internet.
 *    No wallpaper picker, no icon packs, no widgets the user
 *    can add or move yet — the feed cards are fixed.
 */
#ifndef FISIX_LVGL_REBOUND_H
#define FISIX_LVGL_REBOUND_H

void lvgl_rebound_init(void);
void lvgl_rebound_show(void);   /* (re)build + force a full redraw */
void lvgl_rebound_resume(void); /* called when an old-GUI app window closes */

#endif
