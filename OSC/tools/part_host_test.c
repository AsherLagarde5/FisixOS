/* part_host_test.c - host test for FisixOS GPT/MBR partitioning
 * and multi-OS detection.
 *
 * Builds part.c + fat.c + block.c + bootcfg.c on the host and
 * exercises them against real disk-image files through a
 * file-backed fisix_block_dev_t (the same interface the
 * bootloader's `part` command uses with UEFI Block I/O).
 *
 * Build from OSC/:
 *   gcc -O1 -g -Wall -Wextra -Ikernel/drivers \
 *       tools/part_host_test.c kernel/drivers/part.c \
 *       kernel/drivers/fat.c kernel/drivers/block.c \
 *       kernel/drivers/bootcfg.c -o /tmp/part_host_test
 * Run:
 *   /tmp/part_host_test [multiboot.img] [mbr.img]
 *   Defaults: tools/multiboot_test.img, tools/mbr_test.img
 *
 * What it proves (on a 256 MiB GPT disk image):
 *  1. Fresh GPT: probe finds an empty GPT, usable 34..N-34.
 *  2. Three partitions side by side (FisixOS ESP 64M, Windows
 *     96M, Linux 64M): listed, 1 MiB aligned, no overlaps.
 *  3. Overlap and out-of-range adds are refused.
 *  4. Resize grows Linux 64M -> 80M; neighbours unchanged.
 *  5. Delete Windows, then a new partition reuses the freed gap.
 *  6. part_set_boot marks the ESP bootable and clears the rest.
 *  7. Corrupting the primary GPT entries still probes via the
 *     backup header (then the corruption is repaired).
 *  8. A 64 MiB MBR disk: two primaries, boot flag moves with
 *     part_set_boot, grow-into-neighbour is refused, delete works.
 *  9. OS detection: a FAT volume holding EFI/BOOT/BOOTX64.EFI
 *     + KERNEL.BIN is FisixOS; one holding
 *     EFI/MICROSOFT/BOOT/BOOTMGFW.EFI is Windows; one holding
 *     EFI/UBUNTU/SHIMX64.EFI is Linux (Ubuntu); an empty FAT
 *     volume is Unknown. The three volumes are then written
 *     into their partitions, so tools/verify_multiboot_disk.py
 *     can check the finished disk independently.
 * 10. BOOT.CFG parse/format round-trips; bad values are ignored.
 * 11. block_read_bytes/block_write_bytes handle unaligned ranges.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "part.h"
#include "fat.h"
#include "block.h"
#include "bootcfg.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* ---- file-backed block device ---- */
typedef struct { FILE *f; uint64_t sectors; } file_dev_t;
static int file_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf)
{
    file_dev_t *d = (file_dev_t *)ctx;
    if (lba + count > d->sectors) return -1;
    if (fseek(d->f, (long)(lba * 512), SEEK_SET) != 0) return -1;
    if (fread(buf, 1, (size_t)count * 512, d->f) != (size_t)count * 512) return -1;
    return 0;
}
static int file_write(void *ctx, uint64_t lba, uint32_t count, const uint8_t *buf)
{
    file_dev_t *d = (file_dev_t *)ctx;
    if (lba + count > d->sectors) return -1;
    if (fseek(d->f, (long)(lba * 512), SEEK_SET) != 0) return -1;
    if (fwrite(buf, 1, (size_t)count * 512, d->f) != (size_t)count * 512) return -1;
    return 0;
}
static int file_flush(void *ctx)
{
    file_dev_t *d = (file_dev_t *)ctx;
    return fflush(d->f) == 0 ? 0 : -1;
}
static int make_disk(const char *path, uint64_t bytes, fisix_block_dev_t *dev, file_dev_t *fd)
{
    FILE *f = fopen(path, "w+b");
    if (!f) return -1;
    if (fseek(f, (long)(bytes - 1), SEEK_SET) != 0) { fclose(f); return -1; }
    if (fputc(0, f) == EOF) { fclose(f); return -1; }
    fflush(f);
    fd->f = f; fd->sectors = bytes / 512;
    dev->sectors = bytes / 512; dev->sector_size = 512;
    dev->ctx = fd; dev->read = file_read; dev->write = file_write; dev->flush = file_flush;
    return 0;
}
static const part_entry_t *find_idx(const part_table_t *t, int idx)
{
    int i;
    for (i = 0; i < t->count; i++) if (t->entries[i].index == idx) return &t->entries[i];
    return 0;
}
static int overlaps_ok(const part_table_t *t)
{
    int i, j;
    for (i = 0; i < t->count; i++)
        for (j = i + 1; j < t->count; j++)
            if (t->entries[i].first_lba <= t->entries[j].last_lba &&
                t->entries[j].first_lba <= t->entries[i].last_lba) return 0;
    return 1;
}

/* Build a 40 MiB FAT volume in RAM holding one OS's bootloader
 * files, and return it. kind: 0=FisixOS, 1=Windows, 2=Linux. */
static uint8_t *build_os_volume(int kind, size_t *len_out)
{
    const size_t LEN = 40u * 1024u * 1024u;
    uint8_t *vol = (uint8_t *)malloc(LEN);
    int r;
    if (!vol) return 0;
    r = fat_format_fat32(vol, LEN, 1, "OSVOLUME   ");
    if (r != 0) { free(vol); return 0; }
    fat_mkdir(vol, LEN, "EFI");
    if (kind == 0) {
        fat_mkdir(vol, LEN, "EFI/BOOT");
        fat_write_file(vol, LEN, "EFI/BOOT/BOOTX64.EFI", (const uint8_t *)"fake fisix bootloader", 21);
        fat_write_file(vol, LEN, "KERNEL.BIN", (const uint8_t *)"fake kernel", 11);
    } else if (kind == 1) {
        /* "MICROSOFT" is 9 chars: the 8.3-only writer truncates
         * it to "MICROSOF" on disk, and the reader truncates the
         * lookup the same way, so detection still matches. A
         * real Windows ESP uses an LFN entry for this name;
         * LFN creation is a later step (see the docs). */
        fat_mkdir(vol, LEN, "EFI/MICROSOFT");
        fat_mkdir(vol, LEN, "EFI/MICROSOFT/BOOT");
        fat_write_file(vol, LEN, "EFI/MICROSOFT/BOOT/BOOTMGFW.EFI", (const uint8_t *)"fake windows boot manager", 25);
    } else {
        fat_mkdir(vol, LEN, "EFI/UBUNTU");
        fat_write_file(vol, LEN, "EFI/UBUNTU/SHIMX64.EFI", (const uint8_t *)"fake ubuntu shim", 16);
    }
    *len_out = LEN;
    return vol;
}

int main(int argc, char **argv)
{
    const char *gpt_path = argc > 1 ? argv[1] : "tools/multiboot_test.img";
    const char *mbr_path = argc > 2 ? argv[2] : "tools/mbr_test.img";
    fisix_block_dev_t dev;
    file_dev_t fd;
    part_table_t t;
    int r, esp_idx = -1, win_idx = -1, lin_idx = -1, data_idx = -1;
    uint64_t first, last;

    /* ---------- GPT disk: 256 MiB ---------- */
    CHECK(make_disk(gpt_path, 256u * 1024u * 1024u, &dev, &fd) == 0, "create 256 MiB GPT disk image");
    r = part_probe(&dev, &t);
    CHECK(r == PART_ERR_NO_TABLE, "fresh zeroed disk has no table yet");
    CHECK(part_create_gpt(&dev) == PART_OK, "part_create_gpt");
    r = part_probe(&dev, &t);
    CHECK(r == PART_OK && t.scheme == PART_SCHEME_GPT && t.count == 0 &&
          t.first_usable == 34 && t.last_usable == dev.sectors - 34,
          "probe finds empty GPT, usable 34..N-34");

    r = part_add_size(&dev, PART_GUID_ESP, 64u * 2048, "FisixOS ESP", 0, &esp_idx);
    CHECK(r == PART_OK && esp_idx >= 0, "add FisixOS ESP 64M");
    r = part_add_size(&dev, PART_GUID_MS_BASIC, 96u * 2048, "Windows", 0, &win_idx);
    CHECK(r == PART_OK && win_idx >= 0, "add Windows 96M");
    r = part_add_size(&dev, PART_GUID_LINUX_FS, 64u * 2048, "Ubuntu", 0, &lin_idx);
    CHECK(r == PART_OK && lin_idx >= 0, "add Ubuntu 64M");
    r = part_probe(&dev, &t);
    CHECK(r == PART_OK && t.count == 3 && overlaps_ok(&t), "three partitions, no overlaps");
    if (r == PART_OK && t.count == 3) {
        const part_entry_t *e;
        int aligned = 1, i;
        for (i = 0; i < 3; i++) if (t.entries[i].first_lba % 2048 != 0) aligned = 0;
        CHECK(aligned, "all three partitions 1 MiB aligned");
        e = find_idx(&t, esp_idx);
        CHECK(e && e->first_lba == 2048 && e->last_lba - e->first_lba + 1 == 64u * 2048 &&
              strcmp(e->name, "FisixOS ESP") == 0, "ESP at LBA 2048, 64M, named");
        e = find_idx(&t, win_idx);
        CHECK(e && strcmp(e->name, "Windows") == 0, "Windows partition named");
        e = find_idx(&t, lin_idx);
        CHECK(e && strcmp(e->name, "Ubuntu") == 0, "Ubuntu partition named");
    }
    /* Refusals: overlap and out of range. */
    { const part_entry_t *e = find_idx(&t, esp_idx);
      uint64_t f0 = e ? e->first_lba : 2048;
      CHECK(part_add(&dev, PART_GUID_LINUX_FS, f0, f0 + 2048, "Clash", 0, 0) == PART_ERR_OVERLAP,
            "overlapping add refused");
      CHECK(part_add(&dev, PART_GUID_LINUX_FS, dev.sectors - 10, dev.sectors + 100, "PastEnd", 0, 0) == PART_ERR_OUT_OF_RANGE,
            "out-of-range add refused"); }

    /* Resize Linux 64M -> 80M. */
    { const part_entry_t *before = find_idx(&t, lin_idx);
      uint64_t lin_first = before ? before->first_lba : 0;
      uint64_t esp_last_before = 0, win_last_before = 0;
      const part_entry_t *e0 = find_idx(&t, esp_idx), *e1 = find_idx(&t, win_idx);
      if (e0) esp_last_before = e0->last_lba;
      if (e1) win_last_before = e1->last_lba;
      r = part_resize(&dev, lin_idx, lin_first + 80u * 2048 - 1);
      CHECK(r == PART_OK, "resize Ubuntu 64M -> 80M");
      r = part_probe(&dev, &t);
      CHECK(r == PART_OK, "probe after resize");
      if (r == PART_OK) {
          const part_entry_t *e = find_idx(&t, lin_idx);
          CHECK(e && e->last_lba == lin_first + 80u * 2048 - 1, "Ubuntu now 80M");
          e = find_idx(&t, esp_idx);
          CHECK(e && e->last_lba == esp_last_before, "ESP unchanged by resize");
          e = find_idx(&t, win_idx);
          CHECK(e && e->last_lba == win_last_before, "Windows unchanged by resize");
      } }

    /* Delete Windows, reuse the freed gap. */
    CHECK(part_delete(&dev, win_idx) == PART_OK, "delete Windows partition");
    r = part_probe(&dev, &t);
    CHECK(r == PART_OK && t.count == 2 && find_idx(&t, win_idx) == 0, "Windows gone, two left");
    r = part_add_size(&dev, PART_GUID_MS_BASIC, 64u * 2048, "Shared Data", 0, &data_idx);
    CHECK(r == PART_OK && data_idx >= 0, "add Shared Data 64M into freed space");
    r = part_probe(&dev, &t);
    CHECK(r == PART_OK && t.count == 3 && overlaps_ok(&t), "three partitions again, no overlaps");

    /* Boot flag: ESP bootable, others not. */
    CHECK(part_set_boot(&dev, esp_idx) == PART_OK, "part_set_boot ESP");
    r = part_probe(&dev, &t);
    if (r == PART_OK) {
        const part_entry_t *e = find_idx(&t, esp_idx);
        CHECK(e && e->bootable == 1, "ESP is bootable");
        e = find_idx(&t, lin_idx);
        CHECK(e && e->bootable == 0, "Ubuntu is not bootable");
    }
    CHECK(part_largest_free_gap(&dev, &first, &last) == PART_OK && first > 0 && last >= first,
          "largest free gap reported");

    /* Corrupt the primary entries: probe must fall back to backup. */
    { uint8_t saved[32 * 512], corrupt[512];
      int ok = 1;
      if (dev.read(dev.ctx, 2, 32, saved) != 0) ok = 0;
      memset(corrupt, 0xA5, sizeof(corrupt));
      if (ok && dev.write(dev.ctx, 2, 1, corrupt) != 0) ok = 0;
      CHECK(ok, "corrupt primary GPT entries (test setup)");
      r = part_probe(&dev, &t);
      CHECK(r == PART_OK && t.scheme == PART_SCHEME_GPT && t.count == 3,
            "probe falls back to backup GPT after primary corruption");
      if (ok && dev.write(dev.ctx, 2, 32, saved) != 0) ok = 0;
      CHECK(ok, "restore primary GPT entries");
      r = part_probe(&dev, &t);
      CHECK(r == PART_OK && t.count == 3, "probe clean again after restore"); }

    /* ---------- OS detection + write volumes into partitions ---------- */
    { uint8_t *vol; size_t vlen = 0; char label[64];
      part_os_kind_t k;
      vol = build_os_volume(0, &vlen);
      CHECK(vol != 0, "build FisixOS FAT volume");
      if (vol) {
          k = part_os_detect_on_volume(vol, vlen, label, sizeof(label));
          CHECK(k == PART_OS_FISIX && strcmp(label, "FisixOS") == 0, "detect FisixOS volume");
          r = part_probe(&dev, &t);
          if (r == PART_OK) {
              const part_entry_t *e = find_idx(&t, esp_idx);
              CHECK(e != 0, "ESP still present for volume write");
              if (e) CHECK(block_write_bytes(&dev, e->first_lba * 512, vol, vlen) == 0,
                            "write FisixOS volume into ESP partition");
          }
          free(vol);
      }
      vol = build_os_volume(1, &vlen);
      CHECK(vol != 0, "build Windows FAT volume");
      if (vol) {
          k = part_os_detect_on_volume(vol, vlen, label, sizeof(label));
          CHECK(k == PART_OS_WINDOWS && strcmp(label, "Windows") == 0, "detect Windows volume");
          r = part_probe(&dev, &t);
          if (r == PART_OK) {
              const part_entry_t *e = find_idx(&t, data_idx);
              if (e) CHECK(block_write_bytes(&dev, e->first_lba * 512, vol, vlen) == 0,
                            "write Windows volume into Shared Data partition (as its ESP stand-in)");
          }
          free(vol);
      }
      vol = build_os_volume(2, &vlen);
      CHECK(vol != 0, "build Linux FAT volume");
      if (vol) {
          k = part_os_detect_on_volume(vol, vlen, label, sizeof(label));
          CHECK(k == PART_OS_LINUX && strcmp(label, "Linux (Ubuntu)") == 0, "detect Linux (Ubuntu) volume");
          r = part_probe(&dev, &t);
          if (r == PART_OK) {
              const part_entry_t *e = find_idx(&t, lin_idx);
              if (e) CHECK(block_write_bytes(&dev, e->first_lba * 512, vol, vlen) == 0,
                            "write Linux volume into Ubuntu partition");
          }
          free(vol);
      }
      /* Empty FAT volume: unknown. */
      vol = (uint8_t *)malloc(40u * 1024u * 1024u);
      if (vol) {
          fat_format_fat32(vol, 40u * 1024u * 1024u, 1, "EMPTYVOL   ");
          k = part_os_detect_on_volume(vol, 40u * 1024u * 1024u, label, sizeof(label));
          CHECK(k == PART_OS_UNKNOWN, "empty FAT volume is Unknown");
          free(vol);
      }
      /* Final GPT state: three partitions, no overlaps. */
      r = part_probe(&dev, &t);
      CHECK(r == PART_OK && t.count == 3 && overlaps_ok(&t), "final GPT state clean"); }
    block_flush(&dev);
    fclose(fd.f);

    /* ---------- MBR disk: 64 MiB ---------- */
    CHECK(make_disk(mbr_path, 64u * 1024u * 1024u, &dev, &fd) == 0, "create 64 MiB MBR disk image");
    CHECK(part_create_mbr(&dev) == PART_OK, "part_create_mbr");
    { int a = -1, b = -1;
      CHECK(part_add_mbr(&dev, 0x0C, 1, 0, 16u * 2048, &a) == PART_OK && a == 0, "MBR: FAT32 16M bootable in slot 0");
      CHECK(part_add_mbr(&dev, 0x83, 0, 0, 16u * 2048, &b) == PART_OK && b == 1, "MBR: Linux 16M in slot 1");
      r = part_probe(&dev, &t);
      CHECK(r == PART_OK && t.scheme == PART_SCHEME_MBR && t.count == 2, "probe finds MBR with two primaries");
      if (r == PART_OK && t.count == 2) {
          CHECK(t.entries[0].mbr_type == 0x0C && t.entries[0].bootable == 1, "slot 0 is FAT32 + bootable");
          CHECK(t.entries[1].mbr_type == 0x83 && t.entries[1].bootable == 0, "slot 1 is Linux, not bootable");
      }
      CHECK(part_set_boot(&dev, 1) == PART_OK, "MBR: move boot flag to slot 1");
      r = part_probe(&dev, &t);
      if (r == PART_OK) CHECK(t.entries[0].bootable == 0 && t.entries[1].bootable == 1, "boot flag moved");
      /* Grow into the neighbour: refused. Then delete neighbour and grow: ok. */
      { const part_entry_t *e = find_idx(&t, 0);
        uint64_t f0 = e ? e->first_lba : 2048;
        CHECK(part_resize(&dev, 0, f0 + 20u * 2048 - 1) == PART_ERR_OVERLAP,
              "MBR grow into neighbour refused");
        CHECK(part_delete(&dev, 1) == PART_OK, "MBR: delete slot 1");
        CHECK(part_resize(&dev, 0, f0 + 20u * 2048 - 1) == PART_OK,
              "MBR: grow to 20M after neighbour deleted");
        r = part_probe(&dev, &t);
        if (r == PART_OK) CHECK(t.count == 1 && t.entries[0].last_lba == f0 + 20u * 2048 - 1,
                                "MBR: slot 0 is now 20M"); } }
    block_flush(&dev);
    fclose(fd.f);

    /* ---------- BOOT.CFG ---------- */
    { bootcfg_t c, c2; char buf[64];
      CHECK(bootcfg_parse("# comment\ndefault=2\ntimeout=5\nunknown=9\n", &c) == 0 &&
            c.default_choice == 2 && c.timeout_secs == 5,
            "bootcfg parse (comments + unknown keys ignored)");
      CHECK(bootcfg_format(&c, buf, sizeof(buf)) == 0, "bootcfg format");
      CHECK(bootcfg_parse(buf, &c2) == 0 && c2.default_choice == 2 && c2.timeout_secs == 5,
            "bootcfg round-trip");
      CHECK(bootcfg_parse("", &c) == 0 && c.default_choice == 0 && c.timeout_secs == 0,
            "bootcfg empty file = defaults");
      CHECK(bootcfg_parse("default=999\ntimeout=9999\n", &c) == 0 &&
            c.default_choice == 0 && c.timeout_secs == 0,
            "bootcfg out-of-range values ignored"); }

    /* ---------- block byte helpers on a RAM disk ---------- */
    { uint8_t ram[4096]; fisix_block_dev_t rd; fisix_ramdisk_t rdd;
      uint8_t wbuf[64], rbuf[64];
      int i;
      memset(ram, 0, sizeof(ram));
      CHECK(block_ramdisk_init(&rd, &rdd, ram, 8, 512) == 0, "ramdisk init (8 x 512)");
      for (i = 0; i < 64; i++) wbuf[i] = (uint8_t)(i + 1);
      CHECK(block_write_bytes(&rd, 100, wbuf, 64) == 0, "unaligned block write at byte 100");
      memset(rbuf, 0, sizeof(rbuf));
      CHECK(block_read_bytes(&rd, 100, rbuf, 64) == 0 && memcmp(rbuf, wbuf, 64) == 0,
            "unaligned block read back identical");
      CHECK(block_write_bytes(&rd, 500, wbuf, 64) == 0, "cross-sector block write at byte 500");
      memset(rbuf, 0, sizeof(rbuf));
      CHECK(block_read_bytes(&rd, 500, rbuf, 64) == 0 && memcmp(rbuf, wbuf, 64) == 0,
            "cross-sector block read back identical");
      CHECK(block_read_bytes(&rd, 4090, rbuf, 64) != 0, "read past end of device refused"); }

    printf("part: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
