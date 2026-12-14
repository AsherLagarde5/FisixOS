/* lbae.c - Linux Based Advanced Environment (LBAE) foundation.
 * See lbae.h and docs/LBAE.md. Compiled only when the build
 * option FISIX_LBAE=1 is given; the base build filters this
 * file out (OSC/Makefile) and never references it.
 *
 * No Debian code is copied here: the session manager, registry
 * view and syscall audit are FisixOS reimplementations, and
 * .deb handling goes through the existing deb.c unpacker.
 * Future Debian reuse must be license-checked per component
 * (MIT/BSD/GPLv2 only, attribution preserved, clearly
 * separated); anything else is reimplemented. docs/LBAE.md
 * records the boundary.
 */
#include "lbae.h"
#include "deb.h"
#include "deb_linux_syscalls.h"

static lbae_log_fn g_log = 0;
static int g_initialised = 0;

void lbae_set_logger(lbae_log_fn fn)
{
    g_log = fn;
}

static void lbae_log(const char *s)
{
    if (g_log && s) g_log(s);
}

static void lbae_log_u32(uint32_t v)
{
    char buf[12];
    int i = 11;
    buf[i] = '\0';
    if (v == 0) { lbae_log("0"); return; }
    while (v > 0 && i > 0) {
        buf[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    lbae_log(&buf[i]);
}

/* Small freestanding string helpers (no libc in the kernel). */
static uint32_t lb_len(const char *s)
{
    uint32_t n = 0;
    if (s) while (s[n]) n++;
    return n;
}

static void lb_append(char *out, uint32_t cap, const char *s)
{
    uint32_t n = lb_len(out), i = 0;
    if (!out || cap == 0) return;
    while (s && s[i] && n + 1 < cap) out[n++] = s[i++];
    out[n] = '\0';
}

static void lb_append_u32(char *out, uint32_t cap, uint32_t v)
{
    char buf[12];
    int i = 11;
    buf[i] = '\0';
    if (v == 0) { lb_append(out, cap, "0"); return; }
    while (v > 0 && i > 0) {
        buf[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    lb_append(out, cap, &buf[i]);
}

/* ---- Plasma session definition ------------------------------
 * Default LBAE desktop session: KDE Plasma (Wayland). Startup
 * order is the order a real session brings these up: D-Bus
 * session bus first, then the KWin compositor, then the
 * Plasma shell, launched by startplasma-wayland. The Qt6 and
 * KDE Frameworks libraries are listed because every Plasma
 * binary links them; without them ld-linux refuses to start
 * any of the executables. Paths are the standard Debian
 * install locations. */
static const lbae_component_t g_components[] = {
    { "D-Bus session bus", "/usr/bin/dbus-daemon",
      "session IPC; Plasma services register on it" },
    { "KWin Wayland compositor", "/usr/bin/kwin_wayland",
      "display server; needs DRM/KMS, GBM and EGL" },
    { "Plasma shell", "/usr/bin/plasmashell",
      "desktop shell, panels and widgets" },
    { "Plasma session launcher", "/usr/bin/startplasma-wayland",
      "starts the session in order" },
    { "Qt6 core library", "/usr/lib/x86_64-linux-gnu/libQt6Core.so.6",
      "Qt6 runtime every Plasma binary links" },
    { "Qt6 GUI library", "/usr/lib/x86_64-linux-gnu/libQt6Gui.so.6",
      "Qt6 windowing/input layer" },
    { "KDE Frameworks core", "/usr/lib/x86_64-linux-gnu/libKF6CoreAddons.so.6",
      "KDE Frameworks 6 runtime" },
    { "Plasma workspace library", "/usr/lib/x86_64-linux-gnu/libplasma.so.6",
      "Plasma shell library" },
};
#define LBAE_COMPONENT_COUNT \
    ((int)(sizeof(g_components) / sizeof(g_components[0])))

const char *lbae_default_session_name(void)
{
    return "KDE Plasma";
}

const lbae_component_t *lbae_components(int *count)
{
    if (count) *count = LBAE_COMPONENT_COUNT;
    return g_components;
}

uint32_t lbae_capabilities(void)
{
    /* Foundation build: none of the session capabilities exist
       yet (one ring-3 process at a time, no fork/execve/clone,
       no sockets/D-Bus, no KWin/DRM, no mounted writable
       filesystem). Returning 0 is the honest state; each bit
       is set only when the real implementation lands. */
    return 0;
}

static const char *capability_name(uint32_t bit)
{
    switch (bit) {
    case LBAE_CAP_MULTI_PROCESS:  return "multi-process fork/execve/clone + scheduler";
    case LBAE_CAP_SIGNALS:        return "real signal delivery";
    case LBAE_CAP_THREADS_FUTEX:  return "threads + real futex";
    case LBAE_CAP_IPC_SOCKETS:    return "unix sockets/pipe/epoll/eventfd";
    case LBAE_CAP_DBUS:           return "D-Bus session/system bus";
    case LBAE_CAP_DISPLAY_SERVER: return "KWin Wayland (DRM/KMS+GBM+EGL) or X11 display server";
    case LBAE_CAP_RENDERING:      return "Mesa/DRM rendering or software GL path";
    case LBAE_CAP_WRITABLE_FS:    return "mounted writable filesystem with /proc, /dev, /tmp";
    default:                      return "unknown capability";
    }
}

void lbae_session_select(uint32_t components_present,
                         uint32_t capabilities,
                         lbae_session_result_t *out)
{
    uint32_t all = (LBAE_COMPONENT_COUNT >= 32)
        ? 0xFFFFFFFFu
        : ((1u << LBAE_COMPONENT_COUNT) - 1u);
    int i;

    if (!out) return;
    out->requested = lbae_default_session_name();
    out->components_present = components_present & all;
    out->components_missing = all & ~components_present;
    out->capabilities = capabilities;
    out->blocker[0] = '\0';

    if (out->components_missing == 0 &&
        (capabilities & LBAE_CAP_ALL) == LBAE_CAP_ALL) {
        out->kind = LBAE_SESSION_KDE_PLASMA;
        return;
    }

    out->kind = LBAE_SESSION_LVGL_FALLBACK;
    if (out->components_missing != 0) {
        for (i = 0; i < LBAE_COMPONENT_COUNT; i++) {
            if (out->components_missing & (1u << i)) {
                lb_append(out->blocker, sizeof(out->blocker),
                          "missing Plasma component: ");
                lb_append(out->blocker, sizeof(out->blocker),
                          g_components[i].name);
                lb_append(out->blocker, sizeof(out->blocker), " (");
                lb_append(out->blocker, sizeof(out->blocker),
                          g_components[i].path);
                lb_append(out->blocker, sizeof(out->blocker), ")");
                return;
            }
        }
    }
    for (i = 0; i < 8; i++) {
        uint32_t bit = 1u << i;
        if (!(capabilities & bit)) {
            lb_append(out->blocker, sizeof(out->blocker),
                      "missing kernel capability: ");
            lb_append(out->blocker, sizeof(out->blocker),
                      capability_name(bit));
            return;
        }
    }
    lb_append(out->blocker, sizeof(out->blocker),
              "Plasma session unavailable");
}

void lbae_session_probe(lbae_session_result_t *out)
{
    uint32_t present = 0;
    int i;
    for (i = 0; i < LBAE_COMPONENT_COUNT; i++) {
        const uint8_t *data = 0;
        uint32_t len = 0;
        if (deb_file_find_by_path(g_components[i].path,
                                  &data, &len) == DEB_OK)
            present |= (1u << i);
    }
    lbae_session_select(present, lbae_capabilities(), out);
}

lbae_session_kind_t lbae_enter_desktop_session(const char *origin)
{
    lbae_session_result_t r;
    lbae_session_probe(&r);
    lbae_log("[FisixOS] LBAE desktop session (");
    lbae_log(origin ? origin : "boot");
    lbae_log("): default session is ");
    lbae_log(r.requested);
    lbae_log(", components present ");
    {
        uint32_t n = 0, m = r.components_present;
        while (m) { n += m & 1u; m >>= 1; }
        lbae_log_u32(n);
    }
    lbae_log("/");
    lbae_log_u32((uint32_t)LBAE_COMPONENT_COUNT);
    lbae_log("\n");
    if (r.kind == LBAE_SESSION_KDE_PLASMA) {
        /* Unreachable in the foundation build: capabilities are
           0, so select() never returns Plasma. Kept so the flow
           is explicit when the real session supervisor lands. */
        lbae_log("[FisixOS] LBAE: starting KDE Plasma session\n");
    } else {
        lbae_log("[FisixOS] LBAE: KDE Plasma cannot start yet: ");
        lbae_log(r.blocker);
        lbae_log("\n[FisixOS] LBAE: falling back to the LVGL "
                 "desktop (this is not Plasma)\n");
    }
    return r.kind;
}

/* ---- environment / registry -------------------------------- */

void lbae_init(void)
{
    if (g_initialised) return;
    g_initialised = 1;
    /* Embedded .debs (libc6, hello, ...) through the existing
       deb.c path, exactly as the terminal/GUI install them. */
    deb_install_embedded();
    lbae_log("[FisixOS] LBAE environment ready: ");
    lbae_log_u32((uint32_t)deb_count());
    lbae_log(" Debian package(s) installed, default desktop "
             "session is KDE Plasma (see docs/LBAE.md)\n");
}

int lbae_install_deb(const uint8_t *data, uint32_t len,
                     char *err, uint32_t err_cap)
{
    return deb_install(data, len, err, err_cap);
}

int lbae_run_installed(const char *pkg, const char *path,
                       char *err, uint32_t err_cap)
{
    return deb_run(pkg, path, err, err_cap);
}

int lbae_remove_package(const char *name)
{
    return deb_remove(name);
}

int lbae_package_count(void)
{
    return deb_count();
}

int lbae_package_summary(int idx, char *out, uint32_t cap)
{
    /* deb_pkg_t is large (file table); keep it off the stack. */
    static deb_pkg_t pkg;
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (deb_get(idx, &pkg) != DEB_OK) return -1;
    lb_append(out, cap, pkg.name);
    lb_append(out, cap, " ");
    lb_append(out, cap, pkg.version);
    lb_append(out, cap, " ");
    lb_append(out, cap, pkg.arch);
    lb_append(out, cap, " (");
    lb_append_u32(out, cap, (uint32_t)pkg.file_count);
    lb_append(out, cap, " files)");
    return 0;
}

/* ---- Linux syscall surface audit ----------------------------
 * Status is against linux_syscall.c as of this build. Numbers
 * already named in deb_linux_syscalls.h use those constants;
 * the rest are the standard Linux x86_64 numbers for syscalls
 * a Debian desktop session needs but FisixOS does not serve
 * yet (the dispatcher returns -ENOSYS for them). */
static const lbae_syscall_t g_syscalls[] = {
    /* Implemented: real behaviour for the one ring-3 process. */
    { "read", LINUX_SYS_READ, LBAE_SYSCALL_IMPLEMENTED, "memfiles/.deb files; stdin is EOF" },
    { "write", LINUX_SYS_WRITE, LBAE_SYSCALL_IMPLEMENTED, "stdout/stderr to serial" },
    { "writev", LINUX_SYS_WRITEV, LBAE_SYSCALL_IMPLEMENTED, "stdout/stderr to serial" },
    { "open", LINUX_SYS_OPEN, LBAE_SYSCALL_IMPLEMENTED, "memfiles/.deb files only" },
    { "openat", LINUX_SYS_OPENAT, LBAE_SYSCALL_IMPLEMENTED, "AT_FDCWD, memfiles/.deb files only" },
    { "close", LINUX_SYS_CLOSE, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "fstat", LINUX_SYS_FSTAT, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "newfstatat", LINUX_SYS_NEWFSTATAT, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "lseek", LINUX_SYS_LSEEK, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "pread64", LINUX_SYS_PREAD64, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "mmap", LINUX_SYS_MMAP, LBAE_SYSCALL_IMPLEMENTED, "anonymous + partial file-backed" },
    { "mprotect", LINUX_SYS_MPROTECT, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "munmap", LINUX_SYS_MUNMAP, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "brk", LINUX_SYS_BRK, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "arch_prctl", LINUX_SYS_ARCH_PRCTL, LBAE_SYSCALL_IMPLEMENTED, "GET_FS/SET_FS only" },
    { "getpid", LINUX_SYS_GETPID, LBAE_SYSCALL_IMPLEMENTED, "always 1 (one process)" },
    { "gettid", LINUX_SYS_GETTID, LBAE_SYSCALL_IMPLEMENTED, "always 1 (one thread)" },
    { "uname", LINUX_SYS_UNAME, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "getcwd", LINUX_SYS_GETCWD, LBAE_SYSCALL_IMPLEMENTED, "always /" },
    { "readlinkat", LINUX_SYS_READLINKAT, LBAE_SYSCALL_IMPLEMENTED, "/proc/self/exe only" },
    { "exit", LINUX_SYS_EXIT, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "exit_group", LINUX_SYS_EXIT_GROUP, LBAE_SYSCALL_IMPLEMENTED, "" },
    { "getrandom", LINUX_SYS_GETRANDOM, LBAE_SYSCALL_IMPLEMENTED, "xorshift64+rdtsc, not cryptographic" },
    /* Stubbed: answered so glibc starts, behaviour faked. */
    { "rt_sigaction", LINUX_SYS_RT_SIGACTION, LBAE_SYSCALL_STUB, "no signals are ever delivered" },
    { "rt_sigprocmask", LINUX_SYS_RT_SIGPROCMASK, LBAE_SYSCALL_STUB, "no signal mask" },
    { "ioctl", LINUX_SYS_IOCTL, LBAE_SYSCALL_STUB, "always -ENOTTY; DRM ioctls need this for real" },
    { "access", LINUX_SYS_ACCESS, LBAE_SYSCALL_STUB, "always -ENOENT" },
    { "sched_yield", LINUX_SYS_SCHED_YIELD, LBAE_SYSCALL_STUB, "no scheduler to yield to" },
    { "madvise", LINUX_SYS_MADVISE, LBAE_SYSCALL_STUB, "advice ignored" },
    { "nanosleep", LINUX_SYS_NANOSLEEP, LBAE_SYSCALL_STUB, "returns immediately" },
    { "chdir", LINUX_SYS_CHDIR, LBAE_SYSCALL_STUB, "no filesystem directories yet" },
    { "gettimeofday", LINUX_SYS_GETTIMEOFDAY, LBAE_SYSCALL_STUB, "zero time" },
    { "clock_gettime", LINUX_SYS_CLOCK_GETTIME, LBAE_SYSCALL_STUB, "zero time" },
    { "time", LINUX_SYS_TIME, LBAE_SYSCALL_STUB, "zero time" },
    { "sysinfo", LINUX_SYS_SYSINFO, LBAE_SYSCALL_STUB, "plausible totals only" },
    { "futex", LINUX_SYS_FUTEX, LBAE_SYSCALL_STUB, "never waits; real futex needed for threads/Qt" },
    { "set_tid_address", LINUX_SYS_SET_TID_ADDRESS, LBAE_SYSCALL_STUB, "" },
    { "set_robust_list", LINUX_SYS_SET_ROBUST_LIST, LBAE_SYSCALL_STUB, "" },
    { "rseq", LINUX_SYS_RSEQ, LBAE_SYSCALL_STUB, "" },
    { "prlimit64", LINUX_SYS_PRLIMIT64, LBAE_SYSCALL_STUB, "" },
    { "statx", LINUX_SYS_STATX, LBAE_SYSCALL_STUB, "-ENOSYS; glibc falls back to newfstatat" },
    /* Missing: -ENOSYS today; a Plasma session needs these. */
    { "fork", 57, LBAE_SYSCALL_MISSING, "session supervisor and every daemon" },
    { "execve", 59, LBAE_SYSCALL_MISSING, "starting kwin_wayland/plasmashell" },
    { "clone", 56, LBAE_SYSCALL_MISSING, "processes and Qt/KDE threads" },
    { "wait4", 61, LBAE_SYSCALL_MISSING, "reaping session children" },
    { "kill", 62, LBAE_SYSCALL_MISSING, "session shutdown, SIGTERM to services" },
    { "poll", 7, LBAE_SYSCALL_MISSING, "D-Bus and Wayland event loops" },
    { "select", 23, LBAE_SYSCALL_MISSING, "legacy event loops" },
    { "pipe", 22, LBAE_SYSCALL_MISSING, "IPC between session processes" },
    { "pipe2", 293, LBAE_SYSCALL_MISSING, "IPC between session processes" },
    { "socket", 41, LBAE_SYSCALL_MISSING, "unix sockets for D-Bus/Wayland" },
    { "connect", 42, LBAE_SYSCALL_MISSING, "D-Bus/Wayland clients" },
    { "accept", 43, LBAE_SYSCALL_MISSING, "D-Bus daemon, KWin" },
    { "bind", 49, LBAE_SYSCALL_MISSING, "D-Bus daemon, KWin" },
    { "listen", 50, LBAE_SYSCALL_MISSING, "D-Bus daemon, KWin" },
    { "socketpair", 53, LBAE_SYSCALL_MISSING, "Qt/KDE internal IPC" },
    { "epoll_create1", 291, LBAE_SYSCALL_MISSING, "Qt/KWin/D-Bus event loops" },
    { "epoll_ctl", 233, LBAE_SYSCALL_MISSING, "Qt/KWin/D-Bus event loops" },
    { "epoll_wait", 232, LBAE_SYSCALL_MISSING, "Qt/KWin/D-Bus event loops" },
    { "eventfd2", 290, LBAE_SYSCALL_MISSING, "Qt event loop wakeups" },
    { "signalfd4", 289, LBAE_SYSCALL_MISSING, "session signal handling" },
    { "timerfd_create", 283, LBAE_SYSCALL_MISSING, "Qt/KWin timers" },
    { "inotify_init1", 294, LBAE_SYSCALL_MISSING, "KDE file watching (KDirWatch)" },
    { "shmget", 29, LBAE_SYSCALL_MISSING, "X11/Wayland shared memory" },
    { "shmat", 30, LBAE_SYSCALL_MISSING, "X11/Wayland shared memory" },
    { "memfd_create", 319, LBAE_SYSCALL_MISSING, "Wayland buffers, KWin" },
    { "mkdir", 83, LBAE_SYSCALL_MISSING, "writable filesystem" },
    { "unlink", 87, LBAE_SYSCALL_MISSING, "writable filesystem" },
    { "rename", 82, LBAE_SYSCALL_MISSING, "writable filesystem, config writes" },
    { "getdents64", 217, LBAE_SYSCALL_MISSING, "directory listing" },
    { "fcntl", 72, LBAE_SYSCALL_MISSING, "fd flags, locking, D-Bus" },
    { "dup", 32, LBAE_SYSCALL_MISSING, "fd plumbing in session processes" },
    { "dup2", 33, LBAE_SYSCALL_MISSING, "fd plumbing in session processes" },
};
#define LBAE_SYSCALL_COUNT \
    ((int)(sizeof(g_syscalls) / sizeof(g_syscalls[0])))

const lbae_syscall_t *lbae_syscall_audit(int *count)
{
    if (count) *count = LBAE_SYSCALL_COUNT;
    return g_syscalls;
}

int lbae_syscall_count_by_status(lbae_syscall_status_t status)
{
    int i, n = 0;
    for (i = 0; i < LBAE_SYSCALL_COUNT; i++)
        if (g_syscalls[i].status == status) n++;
    return n;
}
