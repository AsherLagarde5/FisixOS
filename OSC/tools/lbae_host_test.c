/* Host test: LBAE foundation (docs/LBAE.md).
 *
 * Build from OSC/:
 *   gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Ikernel -Iboot \
 *       tools/lbae_host_test.c kernel/drivers/lbae.c \
 *       kernel/drivers/deb.c kernel/drivers/deb_inflate.c \
 *       kernel/drivers/deb_xz.c kernel/drivers/deb_zstd.c \
 *       kernel/drivers/deb_embedded.c kernel/drivers/deb_embedded_*.c \
 *       kernel/drivers/fat.c \
 *       kernel/drivers/xz/xz_crc32.c kernel/drivers/xz/xz_crc64.c \
 *       kernel/drivers/xz/xz_dec_stream.c \
 *       kernel/drivers/xz/xz_dec_lzma2.c kernel/drivers/xz/xz_dec_bcj.c \
 *       kernel/drivers/zstd/zstddeclib.c \
 *       -o /tmp/lbae_host_test
 * Run: /tmp/lbae_host_test [tools/test-fisixapp.deb]
 *
 * Checks: Plasma is the default session definition; session
 * selection falls back to LVGL with the exact blocker when a
 * component or capability is missing, and selects Plasma only
 * when everything is present; the foundation capability set is
 * honestly empty, so a real probe never claims Plasma; the
 * syscall audit names the missing desktop syscalls; the .deb
 * install/registry/run path works through LBAE. Synthetic/host
 * only: this proves logic, not a running Plasma desktop. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lbae.h"
#include "deb.h"

/* deb.c runs .fse files through proc_run_fse(); record it. */
static int g_fse_runs = 0;
int proc_run_fse(const uint8_t *data, uint32_t len)
{
    (void)data; (void)len;
    g_fse_runs++;
    return 0;
}
/* Stubs for kernel-only paths deb.c references: no GUI bridge
   and no ring-3 entry on the host (the real ELF run is proven
   by tools/ring3_host_test.c and QEMU, see docs/RING3.md). */
int deb_gui_is_bridged(const char *pkg, const char *path)
{ (void)pkg; (void)path; return 0; }
int deb_gui_show(const char *pkg, const char *path)
{ (void)pkg; (void)path; return -1; }
void lvgl_port_resume(void) { }
int ring3_run_elf(const uint8_t *data, uint32_t len,
                  const char *prog_path, char *err, uint32_t err_cap)
{
    (void)data; (void)len; (void)prog_path;
    if (err && err_cap)
        snprintf(err, err_cap, "no ring-3 entry on the host");
    return -1;
}

static int failures = 0;
static int checks = 0;
#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static char g_log[4096];
static void capture_log(const char *s)
{
    strncat(g_log, s, sizeof(g_log) - strlen(g_log) - 1);
}

static void test_session_selection(void)
{
    lbae_session_result_t r;
    int ncomp = 0, i;
    const lbae_component_t *comps = lbae_components(&ncomp);
    uint32_t all = (1u << ncomp) - 1u;

    CHECK(strcmp(lbae_default_session_name(), "KDE Plasma") == 0);
    CHECK(ncomp >= 4);
    /* Startup order: D-Bus, KWin, Plasma shell, launcher. */
    CHECK(strstr(comps[0].path, "dbus-daemon") != NULL);
    CHECK(strstr(comps[1].path, "kwin_wayland") != NULL);
    CHECK(strstr(comps[2].path, "plasmashell") != NULL);
    CHECK(strstr(comps[3].path, "startplasma-wayland") != NULL);
    for (i = 0; i < ncomp; i++)
        CHECK(comps[i].path[0] == '/');

    /* Nothing installed: LVGL fallback, first missing named. */
    lbae_session_select(0, LBAE_CAP_ALL, &r);
    CHECK(r.kind == LBAE_SESSION_LVGL_FALLBACK);
    CHECK(strcmp(r.requested, "KDE Plasma") == 0);
    CHECK(strstr(r.blocker, "dbus-daemon") != NULL);

    /* All files, no capabilities: still fallback, capability
       named -- files alone must never fake a Plasma session. */
    lbae_session_select(all, 0, &r);
    CHECK(r.kind == LBAE_SESSION_LVGL_FALLBACK);
    CHECK(strstr(r.blocker, "fork/execve/clone") != NULL);

    /* One component short: that component is the blocker. */
    lbae_session_select(all & ~(1u << 2), LBAE_CAP_ALL, &r);
    CHECK(r.kind == LBAE_SESSION_LVGL_FALLBACK);
    CHECK(strstr(r.blocker, "plasmashell") != NULL);

    /* Everything present: Plasma, no blocker. */
    lbae_session_select(all, LBAE_CAP_ALL, &r);
    CHECK(r.kind == LBAE_SESSION_KDE_PLASMA);
    CHECK(r.blocker[0] == '\0');
    CHECK(r.components_missing == 0);

    /* Foundation honesty: no capabilities yet, real probe of
       the (empty) installed set falls back and says why, and
       entering the desktop session logs the fallback as LVGL,
       never as Plasma. */
    CHECK(lbae_capabilities() == 0);
    lbae_session_probe(&r);
    CHECK(r.kind == LBAE_SESSION_LVGL_FALLBACK);
    CHECK(r.blocker[0] != '\0');
    g_log[0] = '\0';
    lbae_set_logger(capture_log);
    CHECK(lbae_enter_desktop_session("gaming-exit")
          == LBAE_SESSION_LVGL_FALLBACK);
    CHECK(strstr(g_log, "gaming-exit") != NULL);
    CHECK(strstr(g_log, "falling back to the LVGL desktop") != NULL);
    CHECK(strstr(g_log, "this is not Plasma") != NULL);
    lbae_set_logger(NULL);
}

static void test_syscall_audit(void)
{
    int n = 0, i, seen_fork = 0, seen_execve = 0, seen_clone = 0;
    const lbae_syscall_t *audit = lbae_syscall_audit(&n);
    CHECK(n > 40);
    for (i = 0; i < n; i++) {
        if (strcmp(audit[i].name, "fork") == 0) {
            seen_fork = 1;
            CHECK(audit[i].number == 57);
            CHECK(audit[i].status == LBAE_SYSCALL_MISSING);
        }
        if (strcmp(audit[i].name, "execve") == 0) {
            seen_execve = 1;
            CHECK(audit[i].number == 59);
            CHECK(audit[i].status == LBAE_SYSCALL_MISSING);
        }
        if (strcmp(audit[i].name, "clone") == 0) {
            seen_clone = 1;
            CHECK(audit[i].number == 56);
            CHECK(audit[i].status == LBAE_SYSCALL_MISSING);
        }
        if (strcmp(audit[i].name, "futex") == 0)
            CHECK(audit[i].status == LBAE_SYSCALL_STUB);
        if (strcmp(audit[i].name, "openat") == 0)
            CHECK(audit[i].status == LBAE_SYSCALL_IMPLEMENTED);
    }
    CHECK(seen_fork && seen_execve && seen_clone);
    CHECK(lbae_syscall_count_by_status(LBAE_SYSCALL_IMPLEMENTED) > 0);
    CHECK(lbae_syscall_count_by_status(LBAE_SYSCALL_STUB) > 0);
    CHECK(lbae_syscall_count_by_status(LBAE_SYSCALL_MISSING) > 0);
}

static uint8_t *read_file(const char *path, uint32_t *len)
{
    FILE *f = fopen(path, "rb");
    long n;
    uint8_t *buf;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    *len = (uint32_t)n;
    return buf;
}

static void test_deb_path(const char *deb_path)
{
    uint32_t len = 0;
    uint8_t *data = read_file(deb_path, &len);
    char err[128], summary[128];
    int before = lbae_package_count();

    CHECK(data != NULL);
    if (!data) return;
    err[0] = '\0';
    CHECK(lbae_install_deb(data, len, err, sizeof(err)) == DEB_OK);
    CHECK(lbae_package_count() == before + 1);
    CHECK(lbae_package_summary(before, summary, sizeof(summary)) == 0);
    CHECK(strstr(summary, "fisixapp") != NULL);
    CHECK(lbae_package_summary(999, summary, sizeof(summary)) == -1);

    /* The .fse inside the test .deb runs through LBAE's run
       path (proc_run_fse stub records it). Find its path from
       the registry rather than hard-coding the tar layout. */
    {
        static deb_pkg_t pkg;
        int i, ran = 0;
        CHECK(deb_get(before, &pkg) == DEB_OK);
        for (i = 0; i < pkg.file_count; i++) {
            if (pkg.files[i].elf_kind == DEB_ELF_FSE) {
                int runs_before = g_fse_runs;
                CHECK(lbae_run_installed(pkg.name, pkg.files[i].path,
                                         err, sizeof(err)) == 0);
                CHECK(g_fse_runs == runs_before + 1);
                ran = 1;
                break;
            }
        }
        CHECK(ran);
        CHECK(lbae_remove_package(pkg.name) == DEB_OK);
        CHECK(lbae_package_count() == before);
    }
    free(data);
}

int main(int argc, char **argv)
{
    const char *deb_path = argc > 1 ? argv[1]
                                    : "tools/test-fisixapp.deb";
    test_session_selection();
    test_syscall_audit();
    test_deb_path(deb_path);
    printf("lbae_host_test: %d checks, %d failure(s)\n",
           checks, failures);
    return failures ? 1 : 0;
}
