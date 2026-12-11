/* populate_ffs.c - write host files into an FFS image (GPLv2).
 * Usage: populate_ffs <image.ffs> <host-file> <ffs-path> [<host-file> <ffs-path> ...]
 * Parent directories are created as needed. The image file is updated
 * in place (it must already be formatted with mkfs.ffs).
 * Build: gcc -O2 -Wall -Wextra -I../../kernel/drivers -o populate_ffs \
 *          populate_ffs.c ../../kernel/drivers/ffs_core.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "ffs_core.h"

static int mkdir_parents(ffs_vol_t *vol, const char *path) {
    char tmp[256], *slash;
    size_t n = strlen(path);
    if (n >= sizeof tmp) return -1;
    memcpy(tmp, path, n + 1);
    slash = tmp + 1;
    while ((slash = strchr(slash, '/')) != NULL) {
        *slash = 0;
        if (tmp[1] != 0) {
            uint8_t type = 0;
            if (ffs_stat(vol, tmp, &type, NULL) != 0) {
                if (ffs_mkdir(vol, tmp) != 0) return -1;
            } else if (type != FFS_TYPE_DIR) {
                return -1;
            }
        }
        *slash = '/';
        slash++;
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *image;
    FILE *f;
    long n;
    uint8_t *img;
    ffs_vol_t vol;
    int i, rc = 0;
    if (argc < 4 || (argc % 2) != 0) {
        fprintf(stderr, "usage: %s <image.ffs> <host-file> <ffs-path> [...]\n", argv[0]);
        return 2;
    }
    image = argv[1];
    f = fopen(image, "rb");
    if (!f) { fprintf(stderr, "populate_ffs: cannot read %s\n", image); return 1; }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    img = (uint8_t *)malloc((size_t)n);
    if (!img || fread(img, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "populate_ffs: read failed\n");
        fclose(f);
        return 1;
    }
    fclose(f);
    if (ffs_mount(&vol, img, (size_t)n) != 0) {
        fprintf(stderr, "populate_ffs: %s is not a valid FFS volume\n", image);
        free(img);
        return 1;
    }
    ffs_now_seconds = (uint64_t)time(NULL);
    for (i = 2; i + 1 < argc; i += 2) {
        const char *host = argv[i], *dest = argv[i + 1];
        FILE *hf = fopen(host, "rb");
        long hn;
        uint8_t *data;
        if (!hf) { fprintf(stderr, "populate_ffs: cannot read %s\n", host); rc = 1; break; }
        fseek(hf, 0, SEEK_END);
        hn = ftell(hf);
        fseek(hf, 0, SEEK_SET);
        data = (uint8_t *)malloc((size_t)(hn > 0 ? hn : 1));
        if (!data || (hn > 0 && fread(data, 1, (size_t)hn, hf) != (size_t)hn)) {
            fprintf(stderr, "populate_ffs: read failed for %s\n", host);
            fclose(hf);
            rc = 1;
            break;
        }
        fclose(hf);
        if (mkdir_parents(&vol, dest) != 0 ||
            ffs_write_file(&vol, dest, data, (uint32_t)hn) != 0) {
            fprintf(stderr, "populate_ffs: write failed for %s\n", dest);
            free(data);
            rc = 1;
            break;
        }
        printf("populate_ffs: %s -> %s (%ld bytes)\n", host, dest, hn);
        free(data);
    }
    if (rc == 0) {
        ffs_sync(&vol);
        f = fopen(image, "wb");
        if (!f || fwrite(img, 1, (size_t)n, f) != (size_t)n) {
            fprintf(stderr, "populate_ffs: write-back failed\n");
            rc = 1;
        }
        if (f) fclose(f);
    }
    free(img);
    return rc;
}
