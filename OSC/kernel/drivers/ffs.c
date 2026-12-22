/* FFS kernel driver for FisixOS (GPLv2). Thin wrapper over ffs_core.c. */
#include "ffs.h"
#include <string.h>

static ffs_vol_t g_vol;
static int g_mounted = 0;

int ffs_kernel_mount(uint8_t *img, size_t len) {
    if (ffs_mount(&g_vol, img, len) != 0) {
        g_mounted = 0;
        return -1;
    }
    g_mounted = 1;
    return 0;
}

ffs_vol_t *ffs_kernel_volume(void) {
    return g_mounted ? &g_vol : 0;
}

int ffs_kernel_sync(void) {
    if (!g_mounted) return -1;
    return ffs_sync(&g_vol);
}

int ffs_kernel_mkdir(const char *path) {
    if (!g_mounted) return -1;
    return ffs_mkdir(&g_vol, path);
}

int ffs_kernel_write(const char *path, const uint8_t *data, uint32_t len) {
    if (!g_mounted) return -1;
    return ffs_write_file(&g_vol, path, data, len);
}

int ffs_kernel_read(const char *path, uint8_t *out, size_t out_cap, uint32_t *out_len) {
    /* Match ffs_read_file: a failed read reports 0 bytes, even when
       the volume is not mounted and the core is never reached. */
    if (out_len) *out_len = 0;
    if (!g_mounted) return -1;
    return ffs_read_file(&g_vol, path, out, out_cap, out_len);
}

int ffs_kernel_list(const char *path, char *out, size_t out_cap) {
    if (!g_mounted) return -1;
    return ffs_list(&g_vol, path, out, out_cap);
}

int ffs_kernel_delete(const char *path) {
    if (!g_mounted) return -1;
    return ffs_delete(&g_vol, path);
}

int ffs_kernel_truncate(const char *path, uint32_t size) {
    if (!g_mounted) return -1;
    return ffs_truncate(&g_vol, path, size);
}
