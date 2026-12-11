/* FFS host test (GPLv2). Exercises the same ffs_core.c the kernel uses.
 * Build: gcc -O2 -Wall -Wextra -I../kernel/drivers -o ffs_host_test \
 *          ffs_host_test.c ../kernel/drivers/ffs_core.c
 * Run: ./ffs_host_test   (exit 0 = all checks passed)
 * Checks: format geometry from docs/FFS.md test vectors, mkdir, nested
 * dirs, write/read round-trip (small + multi-block + >32 KiB indirect
 * range), overwrite, truncate (shrink + extend), delete, list, stat,
 * persistence across a remount (re-mount the same in-memory image after
 * ffs_sync), and rejection of a corrupted superblock.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "ffs_core.h"

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
    else { printf("ok: %s\n", msg); } } while (0)

int main(void) {
    static uint8_t img[1024 * 1024];
    ffs_vol_t vol;
    char list[4096];
    uint8_t buf[200 * 1024];
    uint8_t out[200 * 1024];
    uint32_t out_len = 0, i;
    uint8_t type = 0;
    uint32_t size = 0;

    ffs_now_seconds = 1793000000u;

    /* --- format: 1 MiB test vector from docs/FFS.md --- */
    CHECK(ffs_format(img, sizeof img, "FFSTEST") == 0, "format 1 MiB");
    CHECK(ffs_mount(&vol, img, sizeof img) == 0, "mount fresh volume");
    CHECK(vol.total_blocks == 256, "total_blocks == 256");
    CHECK(vol.bitmap_blocks == 1, "bitmap_blocks == 1");
    CHECK(vol.inode_count == 64, "inode_count == 64");
    CHECK(vol.inode_table_blocks == 2, "inode_table_blocks == 2");
    CHECK(vol.data_start == 4, "data_start == 4");
    CHECK(strcmp(vol.label, "FFSTEST") == 0, "label FFSTEST");
    CHECK(ffs_list(&vol, "/", list, sizeof list) == 0 && list[0] == 0,
          "root empty after format");

    /* --- directories --- */
    CHECK(ffs_mkdir(&vol, "/docs") == 0, "mkdir /docs");
    CHECK(ffs_mkdir(&vol, "/docs/nested") == 0, "mkdir /docs/nested");
    CHECK(ffs_mkdir(&vol, "/docs") != 0, "mkdir existing fails");
    CHECK(ffs_list(&vol, "/", list, sizeof list) == 0 &&
          strcmp(list, "docs/\n") == 0, "list / shows docs/");

    /* --- small file round-trip --- */
    {
        const char *msg = "hello ffs\n";
        CHECK(ffs_write_file(&vol, "/hello.txt", (const uint8_t *)msg,
                             (uint32_t)strlen(msg)) == 0, "write /hello.txt");
        CHECK(ffs_read_file(&vol, "/hello.txt", out, sizeof out, &out_len) == 0 &&
              out_len == strlen(msg) && memcmp(out, msg, out_len) == 0,
              "read /hello.txt round-trip");
        CHECK(ffs_stat(&vol, "/hello.txt", &type, &size) == 0 &&
              type == FFS_TYPE_FILE && size == strlen(msg), "stat /hello.txt");
    }

    /* --- multi-block file crossing into the indirect range (>32 KiB) --- */
    for (i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)(i * 7 + (i >> 8));
    CHECK(ffs_write_file(&vol, "/docs/nested/big.bin", buf, sizeof buf) == 0,
          "write 200 KiB file (indirect blocks)");
    CHECK(ffs_read_file(&vol, "/docs/nested/big.bin", out, sizeof out, &out_len) == 0 &&
          out_len == sizeof buf && memcmp(out, buf, sizeof buf) == 0,
          "read 200 KiB file round-trip");

    /* --- overwrite shrinks correctly --- */
    CHECK(ffs_write_file(&vol, "/docs/nested/big.bin",
                         (const uint8_t *)"small", 5) == 0,
          "overwrite big file with small");
    CHECK(ffs_read_file(&vol, "/docs/nested/big.bin", out, sizeof out, &out_len) == 0 &&
          out_len == 5 && memcmp(out, "small", 5) == 0,
          "overwritten file reads back small");

    /* --- truncate --- */
    CHECK(ffs_write_file(&vol, "/trunc.txt",
                         (const uint8_t *)"0123456789ABCDEF", 16) == 0,
          "write /trunc.txt");
    CHECK(ffs_truncate(&vol, "/trunc.txt", 4) == 0, "truncate to 4");
    CHECK(ffs_read_file(&vol, "/trunc.txt", out, sizeof out, &out_len) == 0 &&
          out_len == 4 && memcmp(out, "0123", 4) == 0, "truncated content");
    CHECK(ffs_truncate(&vol, "/trunc.txt", 8) == 0, "truncate extend to 8");
    CHECK(ffs_read_file(&vol, "/trunc.txt", out, sizeof out, &out_len) == 0 &&
          out_len == 8 && out[4] == 0 && out[7] == 0,
          "extended region reads as zeroes");

    /* --- delete + non-empty dir refusal --- */
    CHECK(ffs_delete(&vol, "/trunc.txt") == 0, "delete /trunc.txt");
    CHECK(ffs_read_file(&vol, "/trunc.txt", out, sizeof out, &out_len) != 0,
          "deleted file no longer readable");
    CHECK(ffs_delete(&vol, "/docs") != 0, "cannot delete non-empty dir");
    CHECK(ffs_delete(&vol, "/docs/nested/big.bin") == 0, "delete nested file");
    CHECK(ffs_delete(&vol, "/docs/nested") == 0, "delete now-empty dir");
    CHECK(ffs_delete(&vol, "/docs") == 0, "delete /docs");
    CHECK(ffs_list(&vol, "/", list, sizeof list) == 0 &&
          strcmp(list, "hello.txt\n") == 0, "list / after deletes");

    /* --- rename (files only) --- */
    CHECK(ffs_write_file(&vol, "/old.txt",
                         (const uint8_t *)"rename me", 9) == 0,
          "write /old.txt");
    CHECK(ffs_rename(&vol, "/old.txt", "/new.txt") == 0, "rename /old.txt -> /new.txt");
    CHECK(ffs_read_file(&vol, "/new.txt", out, sizeof out, &out_len) == 0 &&
          out_len == 9 && memcmp(out, "rename me", 9) == 0,
          "renamed file reads back");
    CHECK(ffs_read_file(&vol, "/old.txt", out, sizeof out, &out_len) != 0,
          "old name gone after rename");
    CHECK(ffs_rename(&vol, "/docs", "/docs2") != 0, "cannot rename a directory (v1)");

    /* --- persistence across remount + sync --- */
    CHECK(ffs_sync(&vol) == 0, "ffs_sync");
    CHECK(ffs_mount(&vol, img, sizeof img) == 0, "remount same image");
    CHECK(ffs_read_file(&vol, "/hello.txt", out, sizeof out, &out_len) == 0 &&
          out_len == 10 && memcmp(out, "hello ffs\n", 10) == 0,
          "file survives remount");
    CHECK(ffs_list(&vol, "/", list, sizeof list) == 0 &&
          strcmp(list, "hello.txt\nnew.txt\n") == 0, "listing survives remount");

    /* --- corrupted superblock is rejected --- */
    img[0] = 'X';
    CHECK(ffs_mount(&vol, img, sizeof img) != 0, "bad magic rejected");
    img[0] = 'F';
    img[100] ^= 0xFF; /* corrupt a label byte -> CRC mismatch */
    CHECK(ffs_mount(&vol, img, sizeof img) != 0, "bad CRC rejected");

    if (failures) {
        printf("RESULT: %d check(s) FAILED\n", failures);
        return 1;
    }
    printf("RESULT: all FFS host checks passed\n");
    return 0;
}
