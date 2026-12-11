/* FisixOS GNOME-style shell, built on LVGL.
 *
 * The file and function names still say "win8" (lvgl_win8_init /
 * lvgl_win8_show / lvgl_win8_resume) so kernel.c, gui.c and
 * lvgl_apps.c do not need to change — only the look changed.
 * The old Windows 8 Start screen (square coloured tiles, bottom
 * status strip) was replaced 2026-11-30 at Asher's request with a
 * GNOME-style desktop: a dark top bar with Activities on the left
 * and a live RTC clock in the centre, a dark dock on the left
 * with rounded app icons, and a grid of rounded app cards
 * (radius 20) with coloured rounded icon tiles.
 *
 * KDE Plasma was considered and rejected: a real Plasma port
 * would need Qt, KDE Frameworks, a Wayland/X11 compositor and a
 * Linux userspace (libc, processes, D-Bus) — FisixOS is a
 * freestanding kernel with no libc, no process loader and no
 * Linux userspace, so Plasma cannot run on it. The GNOME look
 * is done in LVGL, which is already baked into the kernel.
 *
 * Wired vs stubbed (honest):
 *  - WIRED: an app press shows a toast and calls
 *    gui_open_app_public(name), the existing FisixOS app path
 *    (Terminal/Files/Nano/Calculator/Games/Pong/Minesweeper/Snake
 *    and the .fse apps Browsy/ReTerm/Nano/Pathify/Clipong/Z).
 *    Opening an app suspends LVGL; closing the old-GUI window
 *    (X button or Esc) resumes the shell. Activities toggles
 *    between the main grid and All Apps. The clock reads the
 *    real CMOS RTC.
 *  - STUBBED: Shutdown only opens the generic old-GUI window for
 *    the name (there is no ACPI S5 call from an icon yet); there
 *    is no search box, no workspaces, no user picture, and no
 *    second-monitor support.
 */
#ifndef FISIX_LVGL_WIN8_H
#define FISIX_LVGL_WIN8_H

void lvgl_win8_init(void);
void lvgl_win8_show(void);   /* (re)build + force a full redraw */
void lvgl_win8_resume(void); /* called when an old-GUI app window closes */

#endif
