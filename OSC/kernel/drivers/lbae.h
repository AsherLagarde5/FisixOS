/* lbae.h - Linux Based Advanced Environment (LBAE) foundation.
 *
 * LBAE is an optional build environment (make FISIX_LBAE=1, see
 * OSC/Makefile and docs/LBAE.md). It is NOT compiled into the
 * base build: with FISIX_LBAE off (the default) lbae.c is
 * filtered out of the kernel sources and no caller references
 * it, so the base build does not depend on any of this.
 *
 * What LBAE owns when built in:
 *  - the Debian/Linux compatibility environment on top of the
 *    existing deb.c path (.deb install/run, installed-package
 *    registry views);
 *  - an audit table of the Linux x86_64 syscall surface FisixOS
 *    actually serves (linux_syscall.c) versus what a Debian
 *    desktop session needs, with the gaps named;
 *  - the desktop session manager. The default LBAE desktop
 *    session is KDE Plasma: the session definition below names
 *    Plasma, its expected binaries/paths and startup order, and
 *    the session flow attempts Plasma first.
 *
 * Honest staging: Plasma does not run yet. When any required
 * Plasma component or kernel capability is missing (which is
 * the case in this foundation build), the session manager
 * falls back to the existing LVGL desktop and logs the exact
 * blocker. The LVGL fallback is never labelled Plasma. See
 * docs/LBAE.md for the remaining requirements (Qt6, KDE
 * Frameworks, KWin/Wayland or X11, D-Bus, Mesa/DRM or a
 * software rendering path, multi-process fork/execve/clone).
 *
 * Debian code reuse: this module contains no copied Debian
 * code. It reimplements the session/registry glue in FisixOS
 * style and calls the existing deb.c unpacker. Any future
 * reuse of Debian code must be license-checked per component
 * (MIT/BSD/GPLv2 only, attribution preserved in-tree, clearly
 * separated) before copying; components whose license does
 * not fit are reimplemented instead. See docs/LBAE.md.
 */
#ifndef FISIX_LBAE_H
#define FISIX_LBAE_H

#include <stdint.h>
#include <stddef.h>

/* ---- desktop sessions -------------------------------------- */

typedef enum {
    /* The LBAE default desktop session definition. Selecting
       this means the Plasma components and capabilities below
       were all present; it is never used for the fallback. */
    LBAE_SESSION_KDE_PLASMA = 0,
    /* The existing LVGL desktop, used when Plasma cannot
       start. Always reported as LVGL, never as Plasma. */
    LBAE_SESSION_LVGL_FALLBACK = 1
} lbae_session_kind_t;

/* One expected Plasma-session component: a file that must be
   present in the installed .deb set, in startup order. */
typedef struct {
    const char *name;        /* human-readable component */
    const char *path;        /* expected install path */
    const char *role;        /* what it does in the session */
} lbae_component_t;

/* Kernel/userspace capabilities a Plasma session needs beyond
   the files. None of these exist in the foundation build, so
   lbae_capabilities() returns 0 and the session falls back
   even if every file were installed. */
#define LBAE_CAP_MULTI_PROCESS  (1u << 0) /* fork/execve/clone, scheduler, wait4 */
#define LBAE_CAP_SIGNALS        (1u << 1) /* real rt_sigaction delivery */
#define LBAE_CAP_THREADS_FUTEX  (1u << 2) /* clone threads, real futex */
#define LBAE_CAP_IPC_SOCKETS    (1u << 3) /* unix sockets, pipe, epoll, eventfd */
#define LBAE_CAP_DBUS           (1u << 4) /* session + system bus */
#define LBAE_CAP_DISPLAY_SERVER (1u << 5) /* KWin Wayland (DRM/KMS+GBM+EGL) or X11 */
#define LBAE_CAP_RENDERING      (1u << 6) /* Mesa/DRM GPU or software GL path */
#define LBAE_CAP_WRITABLE_FS    (1u << 7) /* mounted writable /, /proc, /dev, /tmp */
#define LBAE_CAP_ALL 0xFFu

typedef struct {
    lbae_session_kind_t kind;   /* session that will actually run */
    const char *requested;      /* default session name attempted */
    uint32_t components_present;/* bitmask over lbae_components() */
    uint32_t components_missing;
    uint32_t capabilities;      /* LBAE_CAP_* present */
    char blocker[192];          /* exact reason Plasma did not
                                   start; empty only if it did */
} lbae_session_result_t;

/* The Plasma session definition: name, expected binaries and
   startup order. */
const char *lbae_default_session_name(void);
const lbae_component_t *lbae_components(int *count);
uint32_t lbae_capabilities(void);

/* Pure session-selection logic (host-tested): Plasma only when
   every component bit is present AND every capability bit is
   present; otherwise LVGL fallback with the first blocker
   named in out->blocker. */
void lbae_session_select(uint32_t components_present,
                         uint32_t capabilities,
                         lbae_session_result_t *out);

/* Probe the installed .deb set for the Plasma components and
   select the session. Does not start anything. */
void lbae_session_probe(lbae_session_result_t *out);

/* Enter the desktop session (boot, or Gaming-mode exit on
   Z-series handhelds): attempts the Plasma default first,
   falls back to the LVGL desktop with the blocker logged via
   the logger set with lbae_set_logger(). Returns the session
   kind that is actually running. origin is a short label for
   the log line ("boot", "gaming-exit"). */
lbae_session_kind_t lbae_enter_desktop_session(const char *origin);

/* ---- environment / registry -------------------------------- */

typedef void (*lbae_log_fn)(const char *s);
void lbae_set_logger(lbae_log_fn fn);

/* Initialise LBAE: install the embedded .debs through the
   existing deb.c path (same as the terminal/GUI do) and log
   the environment summary. Safe to call once at GUI start. */
void lbae_init(void);

/* .deb install/run through the existing deb.c path. Return
   values are deb.c's DEB_OK / DEB_ERR_* codes (deb_run also
   returns the program exit code on success). */
int lbae_install_deb(const uint8_t *data, uint32_t len,
                     char *err, uint32_t err_cap);
int lbae_run_installed(const char *pkg, const char *path,
                       char *err, uint32_t err_cap);
int lbae_remove_package(const char *name);

/* Installed-package registry view (backed by deb.c). */
int lbae_package_count(void);
/* One-line "name version arch (N files)" summary. Returns 0
   on success, -1 when idx is out of range. */
int lbae_package_summary(int idx, char *out, uint32_t cap);

/* ---- Linux syscall surface audit --------------------------- */

typedef enum {
    LBAE_SYSCALL_IMPLEMENTED = 0, /* real behaviour in linux_syscall.c */
    LBAE_SYSCALL_STUB = 1,        /* answered, but faked/limited */
    LBAE_SYSCALL_MISSING = 2      /* -ENOSYS today */
} lbae_syscall_status_t;

typedef struct {
    const char *name;
    int number;                   /* Linux x86_64 number */
    lbae_syscall_status_t status;
    const char *note;             /* limit, or who needs it */
} lbae_syscall_t;

/* Audit of the syscall surface a Debian desktop session needs,
   against linux_syscall.c and deb_linux_syscalls.h. */
const lbae_syscall_t *lbae_syscall_audit(int *count);
int lbae_syscall_count_by_status(lbae_syscall_status_t status);

#endif
