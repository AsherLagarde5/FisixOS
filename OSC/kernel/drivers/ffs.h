/* FFS kernel driver for FisixOS (GPLv2).
 * Wraps the shared core (ffs_core.c) with a FisixOS-facing API.
 * The kernel works on a volume image in memory: the UEFI loader hands the
 * driver a buffer (a whole FFS partition image read via EFI_BLOCK_IO or
 * the EFI file protocol), and the driver works on that buffer; callers
 * write the buffer back to disk to persist. This matches how fat.c and
 * fisixff.c already work in this tree (image-in-memory readers).
 * A future step is a block-device backend that reads/writes blocks
 * through EFI_BLOCK_IO directly instead of a whole-image buffer.
 */
#ifndef FISIX_FFS_H
#define FISIX_FFS_H

#include <stdint.h>
#include <stddef.h>
#include "ffs_core.h"

/* Mount an FFS volume image already loaded in memory. Returns 0 or <0. */
int ffs_kernel_mount(uint8_t *img, size_t len);
/* The mounted volume, or 0 if none is mounted. */
ffs_vol_t *ffs_kernel_volume(void);
/* Write the superblock back (clean flag + free-block count). */
int ffs_kernel_sync(void);

int ffs_kernel_mkdir(const char *path);
int ffs_kernel_write(const char *path, const uint8_t *data, uint32_t len);
int ffs_kernel_read(const char *path, uint8_t *out, size_t out_cap, uint32_t *out_len);
int ffs_kernel_list(const char *path, char *out, size_t out_cap);
int ffs_kernel_delete(const char *path);
int ffs_kernel_truncate(const char *path, uint32_t size);

#endif
