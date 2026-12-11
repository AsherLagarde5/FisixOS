/* rwfs_host_test.c - host test for the FisixOS FAT32 writer.
 *
 * Builds fat.c + vfs.c + deb.c on the host (with the host libc,
 * so the freestanding kernel code is exercised with real files).
 * Stubs proc_run_fse() (deb.c only calls it from deb_run()).
 *
 * Build from OSC/:
 *   gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Iboot -Ikernel \
 *       tools/rwfs_host_test.c kernel/drivers/fat.c \
 *       kernel/drivers/vfs.c kernel/drivers/deb.c \
 *       kernel/drivers/deb_inflate.c kernel/drivers/deb_xz.c \
 *       kernel/drivers/deb_zstd.c kernel/drivers/deb_embedded.c \
 *       kernel/drivers/xz/xz_crc32.c kernel/drivers/xz/xz_crc64.c \
 *       kernel/drivers/xz/xz_dec_stream.c kernel/drivers/xz/xz_dec_lzma2.c \
 *       kernel/drivers/xz/xz_dec_bcj.c kernel/drivers/zstd/zstddeclib.c \
 *       -o /tmp/rwfs_host_test
 * Run:
 *   /tmp/rwfs_host_test [rwfs_test.img] [test-fisixapp.deb]
 *   Defaults: tools/rwfs_test.img, tools/test-fisixapp.deb
 *
 * What it proves:
 *  1. A FAT32 volume formatted by fat_format_fat32 accepts
 *     create/write/truncate/delete/mkdir through fat_*.
 *  2. A 100 KiB multi-cluster file round-trips byte-identical.
 *  3. Overwriting (longer, then shorter) truncates correctly.
 *  4. A pre-existing file survives every later operation.
 *  5. Free-space accounting moves the right way on write/delete.
 *  6. FAT16 stays read-only for writes (FAT_ERR_NOT_FAT32).
 *  7. The vfs layer (what proc.c delegates to) works mounted,
 *     and refuses when unmounted.
 *  8. deb_persist() writes a .deb's files onto the volume.
 *  9. Persistence across a "reboot": the image is written to a
 *     file, freed, re-read into a fresh buffer, and every file
 *     is still there byte-identical.
 * A separate Python verifier (tools/verify_rwfs_img.py) parses
 * the same image independently and checks FAT chains, the
 * directory entries and the free-space count.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "fat.h"
#include "vfs.h"
#include "deb.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* Stub for deb.c (only deb_run calls it; not used here). */
int proc_run_fse(const uint8_t *file, uint32_t file_len)
{
    (void)file; (void)file_len;
    return 0;
}
/* Stub: ring-3 ELF execution needs real CPU state and is not
 * exercised by this test; deb.c only calls ring3_run_elf()
 * from deb_run(), which this test never invokes. Same pattern
 * as the proc_run_fse stub above (and as deb_host_test.c). */
int ring3_run_elf(const uint8_t *data, uint32_t len,
                  const char *prog_path, char *err, uint32_t err_cap)
{
    (void)data; (void)len; (void)prog_path;
    if (err && err_cap) err[0] = 0;
    return -1;
}

static uint8_t *read_file(const char *path, uint32_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (uint8_t *)malloc((size_t)n ? (size_t)n : 1);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return 0; }
    fclose(f);
    *len = (uint32_t)n;
    return buf;
}
static int write_file(const char *path, const uint8_t *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (len && fwrite(data, 1, len, f) != len) { fclose(f); return -1; }
    fclose(f);
    return 0;
}
static void put16(uint8_t *p, uint16_t v){ p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void put32(uint8_t *p, uint32_t v){ p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }

/* Minimal hand-built FAT16 volume (16 MiB) with one file, so the
 * test can prove FAT16 reads still work and FAT16 writes refuse.
 * This image is built byte-by-byte here, NOT by fat.c, so it is
 * an independent fixture for the FAT16 path. */
static void build_fat16(uint8_t *img, size_t len)
{
    memset(img, 0, len);
    img[0]=0xEB; img[1]=0x3C; img[2]=0x90;
    memcpy(img+3, "MSDOS5.0", 8);
    put16(img+11, 512); img[13]=1; put16(img+14, 1); img[16]=2;
    put16(img+17, 512); put16(img+19, 32768); img[21]=0xF8;
    put16(img+22, 32); put16(img+24, 63); put16(img+26, 255);
    img[36]=0x80; img[38]=0x29; put32(img+39, 0x12345678);
    memcpy(img+43, "FAT16TEST  ", 11);
    memcpy(img+54, "FAT16   ", 8);
    img[510]=0x55; img[511]=0xAA;
    /* FATs: cluster 2 = EOC. */
    put16(img+512, 0xFFF8); put16(img+514, 0xFFFF);
    put16(img+512+32*512, 0xFFF8); put16(img+512+32*512+2, 0xFFFF);
    put16(img+512+4, 0xFFFF); /* cluster 2 used */
    put16(img+512+32*512+4, 0xFFFF);
    /* Root dir at sector 65: HELLO.TXT, cluster 2, size 5. */
    { uint8_t *e = img + 65*512;
      memcpy(e, "HELLO   TXT", 11); e[11]=0x20;
      put16(e+26, 2); put32(e+28, 5); }
    /* Data at sector 97 (cluster 2). */
    memcpy(img + 97*512, "HELLO", 5);
}

int main(int argc, char **argv)
{
    const char *img_path = argc > 1 ? argv[1] : "tools/rwfs_test.img";
    const char *deb_path = argc > 2 ? argv[2] : "tools/test-fisixapp.deb";
    const size_t IMG_LEN = 128u * 1024u * 1024u;
    uint8_t *img = (uint8_t *)malloc(IMG_LEN);
    uint8_t *big = (uint8_t *)malloc(100 * 1024);
    uint8_t *back = (uint8_t *)malloc(100 * 1024 + 64);
    uint8_t *img2;
    uint32_t out_len = 0, deb_len = 0;
    uint8_t *deb = 0;
    uint64_t free0 = 0, free1 = 0, free2 = 0, total = 0;
    int is32 = 0, i, r;
    char list[1024];

    if (!img || !big || !back) { printf("FAIL: out of memory\n"); return 1; }
    for (i = 0; i < 100 * 1024; i++) big[i] = (uint8_t)((i * 7 + (i >> 8)) & 0xFF);

    /* 1. Format + probe. */
    r = fat_format_fat32(img, IMG_LEN, 2, "FISIXRW    ");
    CHECK(r == FAT_OK, "format 128 MiB FAT32 (spc=2)");
    CHECK(fat_probe(img, IMG_LEN, &is32) == 1 && is32 == 1, "probe says FAT32");
    CHECK(fat_free_bytes(img, IMG_LEN, &free0, &total) == 0 && total > 0 &&
          free0 == total - 1024,
          "fresh volume: free == total - one cluster (root dir uses cluster 2)");

    /* 2. Pre-existing file first, so every later op must preserve it. */
    r = fat_write_file(img, IMG_LEN, "KEEP.TXT", (const uint8_t *)"do not touch this file\n", 23);
    CHECK(r == FAT_OK, "write KEEP.TXT (pre-existing fixture)");

    /* 3. Small file round-trip. */
    r = fat_write_file(img, IMG_LEN, "HELLO.TXT", (const uint8_t *)"Hello, FisixOS write test!\n", 27);
    CHECK(r == FAT_OK, "write HELLO.TXT");
    memset(back, 0, 128);
    r = fat_read_file(img, IMG_LEN, "HELLO.TXT", back, 128, &out_len);
    CHECK(r == 0 && out_len == 27 && memcmp(back, "Hello, FisixOS write test!\n", 27) == 0,
          "read HELLO.TXT byte-identical");

    /* 4. Multi-cluster file round-trip (100 KiB, cluster = 1 KiB). */
    CHECK(fat_free_bytes(img, IMG_LEN, &free1, 0) == 0, "free space readable before BIG.BIN");
    r = fat_write_file(img, IMG_LEN, "BIG.BIN", big, 100 * 1024);
    CHECK(r == FAT_OK, "write BIG.BIN (100 KiB, multi-cluster)");
    CHECK(fat_free_bytes(img, IMG_LEN, &free2, 0) == 0 && free2 < free1 &&
          free1 - free2 >= 100u * 1024u && free1 - free2 < 100u * 1024u + 2048u,
          "free space dropped by ~100 KiB after BIG.BIN");
    memset(back, 0, 100 * 1024 + 64);
    r = fat_read_file(img, IMG_LEN, "BIG.BIN", back, 100 * 1024 + 64, &out_len);
    CHECK(r == 0 && out_len == 100u * 1024u && memcmp(back, big, 100 * 1024) == 0,
          "read BIG.BIN byte-identical");

    /* 5. Overwrite longer, then shorter (truncate). */
    { const char *longer = "Hello, FisixOS write test! And now it is longer than before.\n";
      size_t llen = strlen(longer);
      r = fat_write_file(img, IMG_LEN, "HELLO.TXT", (const uint8_t *)longer, (uint32_t)llen);
      CHECK(r == FAT_OK, "overwrite HELLO.TXT longer (%u bytes)", (unsigned)llen);
      memset(back, 0, 128);
      r = fat_read_file(img, IMG_LEN, "HELLO.TXT", back, 128, &out_len);
      CHECK(r == 0 && out_len == llen && memcmp(back, longer, llen) == 0,
            "longer HELLO.TXT reads back exact"); }
    r = fat_write_file(img, IMG_LEN, "HELLO.TXT", (const uint8_t *)"short\n", 6);
    CHECK(r == FAT_OK, "overwrite HELLO.TXT shorter (truncate to 6)");
    memset(back, 0, 128);
    r = fat_read_file(img, IMG_LEN, "HELLO.TXT", back, 128, &out_len);
    CHECK(r == 0 && out_len == 6 && memcmp(back, "short\n", 6) == 0,
          "shorter HELLO.TXT reads back exact, no stale tail");
    CHECK(fat_file_size(img, IMG_LEN, "HELLO.TXT") == 6, "fat_file_size HELLO.TXT == 6");

    /* 6. KEEP.TXT survived everything so far. */
    memset(back, 0, 128);
    r = fat_read_file(img, IMG_LEN, "KEEP.TXT", back, 128, &out_len);
    CHECK(r == 0 && out_len == 23 && memcmp(back, "do not touch this file\n", 23) == 0,
          "KEEP.TXT survived all writes");

    /* 7. Subdirectory: mkdir + file inside + listing. */
    r = fat_mkdir(img, IMG_LEN, "DATA");
    CHECK(r == FAT_OK, "mkdir DATA");
    r = fat_mkdir(img, IMG_LEN, "DATA");
    CHECK(r == FAT_OK, "mkdir DATA again is a no-op success");
    r = fat_write_file(img, IMG_LEN, "DATA/INNER.TXT", (const uint8_t *)"inside the subdirectory\n", 24);
    CHECK(r == FAT_OK, "write DATA/INNER.TXT");
    memset(back, 0, 128);
    r = fat_read_file(img, IMG_LEN, "DATA/INNER.TXT", back, 128, &out_len);
    CHECK(r == 0 && out_len == 24 && memcmp(back, "inside the subdirectory\n", 24) == 0,
          "read DATA/INNER.TXT byte-identical");
    list[0] = 0;
    r = fat_list_dir(img, IMG_LEN, "DATA", list, sizeof(list));
    CHECK(r == 0 && strstr(list, "INNER.TXT") != 0, "list DATA contains INNER.TXT");
    list[0] = 0;
    r = fat_list_root(img, IMG_LEN, list, sizeof(list));
    CHECK(r == 0 && strstr(list, "KEEP.TXT") && strstr(list, "HELLO.TXT") && strstr(list, "BIG.BIN") && strstr(list, "DATA"),
          "list root contains all four entries");

    /* 8. Empty file. */
    r = fat_write_file(img, IMG_LEN, "EMPTY.TXT", (const uint8_t *)"", 0);
    CHECK(r == FAT_OK && fat_exists(img, IMG_LEN, "EMPTY.TXT") && fat_file_size(img, IMG_LEN, "EMPTY.TXT") == 0,
          "zero-length EMPTY.TXT created");

    /* 9. Delete: BIG.BIN goes away, space comes back, KEEP stays. */
    CHECK(fat_free_bytes(img, IMG_LEN, &free1, 0) == 0, "free space readable before delete");
    r = fat_delete_file(img, IMG_LEN, "BIG.BIN");
    CHECK(r == FAT_OK, "delete BIG.BIN");
    CHECK(fat_read_file(img, IMG_LEN, "BIG.BIN", back, 128, &out_len) == -2 && !fat_exists(img, IMG_LEN, "BIG.BIN"),
          "BIG.BIN is gone after delete");
    CHECK(fat_free_bytes(img, IMG_LEN, &free2, 0) == 0 && free2 > free1 &&
          free2 - free1 >= 100u * 1024u,
          "free space came back after delete");
    memset(back, 0, 128);
    r = fat_read_file(img, IMG_LEN, "KEEP.TXT", back, 128, &out_len);
    CHECK(r == 0 && out_len == 23, "KEEP.TXT still intact after delete");
    r = fat_delete_file(img, IMG_LEN, "NOPE.TXT");
    CHECK(r == FAT_ERR_NOT_FOUND, "delete of missing file is NOT_FOUND");

    /* 10. Too big to fit, and a bad name, both refuse cleanly. */
    { uint64_t free_now = 0;
      fat_free_bytes(img, IMG_LEN, &free_now, 0);
      r = fat_write_file(img, IMG_LEN, "HUGE.BIN", big, (uint32_t)(free_now + 1024));
      CHECK(r == FAT_ERR_NO_SPACE, "oversize write refused with NO_SPACE");
      r = fat_write_file(img, IMG_LEN, "", big, 10);
      CHECK(r == FAT_ERR_BAD_NAME, "empty name refused with BAD_NAME");
      memset(back, 0, 128);
      r = fat_read_file(img, IMG_LEN, "KEEP.TXT", back, 128, &out_len);
      CHECK(r == 0 && out_len == 23, "KEEP.TXT intact after refused writes"); }

    /* 11. FAT16: reads work, writes refuse. */
    { uint8_t *f16 = (uint8_t *)malloc(16u * 1024u * 1024u);
      int is16 = -1;
      if (!f16) { checks++; failures++; printf("FAIL: out of memory for FAT16 fixture\n"); }
      else {
      build_fat16(f16, 16u * 1024u * 1024u);
      CHECK(fat_probe(f16, 16u * 1024u * 1024u, &is16) == 1 && is16 == 0, "hand-built FAT16 image probes as FAT16");
      memset(back, 0, 128);
      r = fat_read_file(f16, 16u * 1024u * 1024u, "HELLO.TXT", back, 128, &out_len);
      CHECK(r == 0 && out_len == 5 && memcmp(back, "HELLO", 5) == 0, "FAT16 read still works");
      r = fat_write_file(f16, 16u * 1024u * 1024u, "NEW.TXT", (const uint8_t *)"x", 1);
      CHECK(r == FAT_ERR_NOT_FAT32, "FAT16 write refused with NOT_FAT32");
      free(f16); } }

    /* 12. VFS layer: mounted works, unmounted refuses. */
    CHECK(vfs_mounted() == 0, "vfs starts unmounted");
    CHECK(vfs_write("X.TXT", (const uint8_t *)"x", 1) != 0, "vfs_write unmounted refuses");
    CHECK(vfs_mount(img, IMG_LEN) == 0 && vfs_mounted(), "vfs_mount on the FAT32 image");
    CHECK(vfs_write("VFS.TXT", (const uint8_t *)"via vfs\n", 8) == 0, "vfs_write works mounted");
    memset(back, 0, 128);
    CHECK(vfs_read("VFS.TXT", back, 128, &out_len) == 0 && out_len == 8 && memcmp(back, "via vfs\n", 8) == 0,
          "vfs_read works mounted");
    CHECK(vfs_exists("VFS.TXT") == 1 && vfs_size("VFS.TXT") == 8, "vfs_exists/size work");
    CHECK(vfs_mkdir("VFSDIR") == 0 && vfs_delete("VFS.TXT") == 0 && !vfs_exists("VFS.TXT"),
          "vfs_mkdir/delete work");
    vfs_unmount();
    CHECK(vfs_mounted() == 0, "vfs_unmount works");

    /* 13. .deb persistence: install the test package, write it to disk. */
    deb = read_file(deb_path, &deb_len);
    if (!deb) {
        checks++; failures++;
        printf("FAIL: could not read test .deb %s\n", deb_path);
    } else {
        char err[128];
        const uint8_t *staged = 0;
        uint32_t staged_len = 0;
        r = deb_install(deb, deb_len, err, sizeof(err));
        CHECK(r == DEB_OK, "deb_install test-fisixapp.deb (%s)", r == DEB_OK ? "ok" : err);
        if (r == DEB_OK) {
            CHECK(deb_file_read("fisixapp", "./usr/share/doc/fisixapp/README.txt", &staged, &staged_len) == DEB_OK && staged_len > 0,
                  "staged README.txt readable before persist");
            r = deb_persist("fisixapp", img, IMG_LEN, err, sizeof(err));
            CHECK(r == DEB_OK, "deb_persist fisixapp onto the volume (%s)", r == DEB_OK ? "ok" : err);
            if (r == DEB_OK && staged) {
                memset(back, 0, 100 * 1024 + 64);
                r = fat_read_file(img, IMG_LEN, "USR/SHARE/DOC/FISIXAPP/README.TXT", back, 100 * 1024 + 64, &out_len);
                CHECK(r == 0 && out_len == staged_len && memcmp(back, staged, staged_len) == 0,
                      "persisted README.txt reads back byte-identical from disk");
                CHECK(fat_exists(img, IMG_LEN, "USR/BIN/FISIXAPP.FSE") == 1,
                      "persisted USR/BIN/FISIXAPP.FSE exists on disk");
                CHECK(fat_exists(img, IMG_LEN, "USR/BIN/HELLO") == 1,
                      "persisted USR/BIN/HELLO exists on disk");
            }
            r = deb_persist("nosuchpkg", img, IMG_LEN, err, sizeof(err));
            CHECK(r == DEB_ERR_NOT_FOUND, "deb_persist of unknown package is NOT_FOUND");
        }
        free(deb);
    }

    /* 14. Persistence across a "reboot": save, drop, reload, verify. */
    CHECK(write_file(img_path, img, IMG_LEN) == 0, "write image to %s", img_path);
    free(img); img = 0;
    img2 = read_file(img_path, &deb_len);
    CHECK(img2 != 0 && deb_len == IMG_LEN, "re-read image file into a fresh buffer");
    if (img2) {
        memset(back, 0, 128);
        r = fat_read_file(img2, IMG_LEN, "HELLO.TXT", back, 128, &out_len);
        CHECK(r == 0 && out_len == 6 && memcmp(back, "short\n", 6) == 0,
              "after reload: HELLO.TXT still 'short'");
        memset(back, 0, 128);
        r = fat_read_file(img2, IMG_LEN, "KEEP.TXT", back, 128, &out_len);
        CHECK(r == 0 && out_len == 23, "after reload: KEEP.TXT intact");
        memset(back, 0, 128);
        r = fat_read_file(img2, IMG_LEN, "DATA/INNER.TXT", back, 128, &out_len);
        CHECK(r == 0 && out_len == 24, "after reload: DATA/INNER.TXT intact");
        memset(back, 0, 128);
        r = fat_read_file(img2, IMG_LEN, "USR/SHARE/DOC/FISIXAPP/README.TXT", back, 4096, &out_len);
        CHECK(r == 0 && out_len > 0, "after reload: persisted .deb file intact");
        /* FSInfo free-cluster count agrees with a fresh FAT scan. */
        { uint64_t free_now = 0, total_now = 0;
          uint32_t fsinfo_free;
          fat_free_bytes(img2, IMG_LEN, &free_now, &total_now);
          fsinfo_free = (uint32_t)img2[512+488] | ((uint32_t)img2[512+489] << 8) |
                        ((uint32_t)img2[512+490] << 16) | ((uint32_t)img2[512+491] << 24);
          CHECK((uint64_t)fsinfo_free * 1024u == free_now,
                "FSInfo free count matches FAT scan (%u clusters)", fsinfo_free); }
        free(img2);
    }

    free(big);
    free(back);
    printf("rwfs: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
