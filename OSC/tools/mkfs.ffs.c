/* mkfs.ffs - format a file (partition image) as FFS (GPLv2).
 * Usage:
 *   mkfs.ffs [-l LABEL] [-s SIZE_MB] <image>
 *   mkfs.ffs --check <image>
 *   mkfs.ffs --uuid <image>        print the volume UUID
 * Creates/truncates <image> to SIZE_MB (default 16 MiB) and formats it.
 * --check verifies magic, version, block size and the superblock CRC32,
 * and cross-checks free_blocks against the bitmap.
 * Build: gcc -O2 -Wall -Wextra -I../kernel/drivers -o mkfs.ffs mkfs.ffs.c \
 *          ../kernel/drivers/ffs_core.c
 * (Also: make -C .. mkfs-ffs — see the top-level Makefile note in
 * docs/FFS.md; the tool needs only a host C compiler, no EFI headers.)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
#include "ffs_core.h"

static void usage(const char *prog) {
    fprintf(stderr,
        "usage: %s [-l LABEL] [-s SIZE_MB] <image>\n"
        "       %s --check <image>\n"
        "       %s --uuid <image>\n", prog, prog, prog);
}

static int read_all(const char *path, uint8_t **out, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    long n;
    uint8_t *buf;
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return -1; }
    buf = (uint8_t *)malloc((size_t)n);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf); fclose(f); return -1;
    }
    fclose(f);
    *out = buf; *len_out = (size_t)n;
    return 0;
}

static int do_check(const char *path) {
    uint8_t *img = 0;
    size_t len = 0;
    ffs_vol_t vol;
    uint64_t b, nfree = 0;
    int rc = 1;
    if (read_all(path, &img, &len) != 0) {
        fprintf(stderr, "mkfs.ffs: cannot read %s\n", path);
        return 1;
    }
    if (ffs_mount(&vol, img, len) != 0) {
        fprintf(stderr, "mkfs.ffs: %s is not a valid FFS volume "
                        "(magic/version/block-size/CRC check failed)\n", path);
        free(img);
        return 1;
    }
    for (b = 0; b < vol.total_blocks; b++) {
        /* Bitmap byte for block b lives in bitmap block b/32768,
         * byte (b/8)%4096, bit b%8. */
        const uint8_t *blk = img + (size_t)((vol.bitmap_start + b / (FFS_BLOCK_SIZE * 8)) * FFS_BLOCK_SIZE);
        if (!(blk[(b / 8) % FFS_BLOCK_SIZE] & (uint8_t)(1u << (b % 8)))) nfree++;
    }
    printf("FFS volume: %s\n", path);
    printf("  label: %s\n", vol.label);
    printf("  total_blocks: %llu  inode_count: %llu  data_start: %llu\n",
           (unsigned long long)vol.total_blocks,
           (unsigned long long)vol.inode_count,
           (unsigned long long)vol.data_start);
    printf("  free_blocks (superblock): %llu  free_blocks (bitmap): %llu\n",
           (unsigned long long)vol.free_blocks, (unsigned long long)nfree);
    if (nfree != vol.free_blocks) {
        printf("  WARNING: free_blocks mismatch (superblock is a hint; bitmap wins)\n");
    } else {
        printf("  bitmap consistent\n");
    }
    printf("  superblock CRC32: OK\n");
    rc = 0;
    free(img);
    return rc;
}

static int do_uuid(const char *path) {
    uint8_t *img = 0;
    size_t len = 0;
    int i;
    if (read_all(path, &img, &len) != 0 || len < 512) {
        fprintf(stderr, "mkfs.ffs: cannot read %s\n", path);
        return 1;
    }
    for (i = 0; i < 16; i++) printf("%02x", img[120 + i]);
    printf("\n");
    free(img);
    return 0;
}

int main(int argc, char **argv) {
    const char *label = "FFS";
    const char *image = 0;
    long size_mb = 16;
    int i;
    if (argc < 2) { usage(argv[0]); return 2; }
    if (strcmp(argv[1], "--check") == 0 && argc == 3) return do_check(argv[2]);
    if (strcmp(argv[1], "--uuid") == 0 && argc == 3) return do_uuid(argv[2]);
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) label = argv[++i];
        else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) size_mb = atol(argv[++i]);
        else if (argv[i][0] == '-') { usage(argv[0]); return 2; }
        else image = argv[i];
    }
    if (!image || size_mb < 1 || size_mb > 4096) { usage(argv[0]); return 2; }
    {
        size_t len = (size_t)size_mb * 1024 * 1024;
        uint8_t *img = (uint8_t *)calloc(1, len);
        FILE *f;
        int j;
        if (!img) { fprintf(stderr, "mkfs.ffs: out of memory\n"); return 1; }
        ffs_now_seconds = (uint64_t)time(0);
        if (ffs_format(img, len, label) != 0) {
            fprintf(stderr, "mkfs.ffs: format failed\n");
            free(img);
            return 1;
        }
        /* Random volume UUID (replaces the deterministic placeholder),
         * then repair the superblock CRC32 (it covers the UUID bytes). */
        srand((unsigned)(time(0) ^ 0x5eed5eed));
        for (j = 0; j < 16; j++) img[120 + j] = (uint8_t)(rand() & 0xFF);
        {
            uint32_t crc;
            img[144] = img[145] = img[146] = img[147] = 0;
            crc = ffs_crc32(img, 512);
            img[144] = (uint8_t)crc; img[145] = (uint8_t)(crc >> 8);
            img[146] = (uint8_t)(crc >> 16); img[147] = (uint8_t)(crc >> 24);
        }
        f = fopen(image, "wb");
        if (!f) { fprintf(stderr, "mkfs.ffs: cannot write %s\n", image); free(img); return 1; }
        if (fwrite(img, 1, len, f) != len) {
            fprintf(stderr, "mkfs.ffs: write failed\n");
            fclose(f); free(img); return 1;
        }
        fclose(f);
        printf("mkfs.ffs: %s formatted as FFS, %ld MiB, label \"%s\"\n",
               image, size_mb, label);
        free(img);
        return 0;
    }
}
