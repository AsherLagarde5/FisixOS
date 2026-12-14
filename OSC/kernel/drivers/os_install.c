/* In-OS image installer: see os_install.h. Shares the pure
 * install_image core with the bootloader installer so both
 * verify and write images identically. */
#include "os_install.h"
#include "nvme.h"
#include "part.h"
#include "fat.h"
#include "block.h"
#include "gui.h"
#include "../../boot/install_image.h"
#include <stdint.h>
#include <stddef.h>

void gui_term_push_public(const char *s);
static void *os_rt_services;
void os_install_set_runtime_services(void *runtime_services)
{
    os_rt_services = runtime_services;
}
static void out_line(const char *s) { gui_term_push_public(s); }
static int streq_ci(const char *a, const char *b)
{
    size_t i = 0;
    while (a[i] && b[i]) {
        char x = a[i], y = b[i];
        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return 0;
        i++;
    }
    return a[i] == b[i];
}
static int starts_ci(const char *s, const char *prefix)
{
    size_t i = 0;
    while (prefix[i]) {
        char x = s[i], y = prefix[i];
        if (!x) return 0;
        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return 0;
        i++;
    }
    return 1;
}
/* Static staging: ESP image + install image. BSS, not stack. */
#define OS_ESP_CAP (64u * 1024u * 1024u)
#define OS_IMG_CAP (64u * 1024u * 1024u)
static uint8_t os_esp_img[OS_ESP_CAP];
static uint8_t os_img[OS_IMG_CAP];
static uint8_t os_payload[4u * 1024u * 1024u];

static int guid_is_esp(const uint8_t g[16])
{
    int i;
    for (i = 0; i < 16; i++) if (g[i] != PART_GUID_ESP[i]) return 0;
    return 1;
}
static void guid_ascii(const uint8_t g[16], char *out, size_t cap)
{
    static const char hex[] = "0123456789abcdef";
    static const int order[16] = {3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
    size_t n = 0;
    int i;
    for (i = 0; i < 16 && n + 3 < cap; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[n++] = '-';
        out[n++] = hex[g[order[i]] >> 4];
        out[n++] = hex[g[order[i]] & 15];
    }
    out[n] = 0;
}
/* Find an ESP containing \FISIXOS\<image>, load image+sidecar
 * into RAM, verify SHA-256 (and GPT for whole-disk). */
static int load_verified(const fisix_block_dev_t *dev,
                         const part_table_t *table, int partition_mode,
                         uint32_t *img_len_out, int *esp_index_out)
{
    const char *img_name = partition_mode ? "FISIXOS/PARTITION.IMG"
                                          : "FISIXOS/INSTALL.IMG";
    const char *sha_name = partition_mode ? "FISIXOS/PARTITION.SHA"
                                          : "FISIXOS/INSTALL.SHA";
    int i;
    for (i = 0; i < table->count; i++) {
        const part_entry_t *e = &table->entries[i];
        uint64_t bytes;
        uint32_t img_len = 0, sha_len = 0;
        static uint8_t sha_text[4096];
        uint8_t expected[32];
        if (!guid_is_esp(e->type_guid)) continue;
        bytes = (e->last_lba - e->first_lba + 1) * 512ULL;
        if (bytes > OS_ESP_CAP) continue;
        if (block_read_bytes(dev, e->first_lba * 512ULL,
                             os_esp_img, (size_t)bytes) != 0) continue;
        if (fat_read_file(os_esp_img, (size_t)bytes, img_name,
                          os_img, OS_IMG_CAP, &img_len) != FAT_OK) continue;
        if (fat_read_file(os_esp_img, (size_t)bytes, sha_name,
                          sha_text, sizeof(sha_text) - 1, &sha_len) != FAT_OK) {
            out_line("INSTALL: SHA SIDECAR MISSING - ABORTED");
            return 0;
        }
        sha_text[sha_len] = 0;
        if (ii_sha256_hex_parse((const char *)sha_text, expected) != 0) {
            out_line("INSTALL: SHA SIDECAR BAD - ABORTED");
            return 0;
        }
        if (partition_mode) {
            uint8_t digest[32];
            int k, same = 1, is32 = 0;
            ii_sha256(os_img, img_len, digest);
            for (k = 0; k < 32; k++) if (digest[k] != expected[k]) same = 0;
            if (!same || !fat_probe(os_img, img_len, &is32) || !is32) {
                out_line("INSTALL: IMAGE HASH/FAT CHECK FAILED - ABORTED");
                return 0;
            }
        } else {
            ii_gpt_info_t gpt;
            if (ii_image_check(os_img, img_len, expected, &gpt) != 0) {
                out_line("INSTALL: IMAGE HASH/GPT CHECK FAILED - ABORTED");
                return 0;
            }
        }
        *img_len_out = img_len;
        *esp_index_out = i;
        out_line("INSTALL: IMAGE VERIFIED IN RAM");
        return 1;
    }
    out_line("INSTALL: NO ESP WITH FISIXOS IMAGE FOUND");
    return 0;
}
static int write_verify(const fisix_block_dev_t *dev, uint64_t start_lba,
                        uint32_t img_len)
{
    uint64_t sectors = (img_len + 511) / 512, done = 0;
    static uint8_t sector[512];
    ii_sha256_t ctx;
    uint8_t digest[32], expected[32];
    ii_sha256(os_img, img_len, expected);
    while (done < sectors) {
        uint64_t i;
        for (i = 0; i < 512; i++) {
            uint64_t off = done * 512 + i;
            sector[i] = off < img_len ? os_img[off] : 0;
        }
        if (dev->write(dev->ctx, start_lba + done, 1, sector) != 0) {
            out_line("INSTALL: WRITE FAILED");
            return 0;
        }
        done++;
    }
    if (dev->flush) dev->flush(dev->ctx);
    ii_sha256_init(&ctx);
    done = 0;
    while (done < img_len) {
        uint32_t n = img_len - (uint32_t)done > 512
                         ? 512 : img_len - (uint32_t)done;
        if (dev->read(dev->ctx, start_lba + done / 512, 1, sector) != 0) {
            out_line("INSTALL: READ-BACK FAILED");
            return 0;
        }
        ii_sha256_update(&ctx, sector, n);
        done += 512;
    }
    ii_sha256_final(&ctx, digest);
    { int i; for (i = 0; i < 32; i++) if (digest[i] != expected[i]) {
          out_line("INSTALL: READ-BACK HASH MISMATCH");
          return 0;
      } }
    out_line("INSTALL: READ-BACK HASH VERIFIED");
    return 1;
}
void os_install_command(const char *line)
{
    nvme_info_t info;
    fisix_block_dev_t dev;
    part_table_t table;
    int i;
    (void)os_rt_services; /* BootOrder opt-in is bootloader-only in v1 */
    if (!nvme_init(&info) || nvme_block_dev(&dev) != 0) {
        out_line("INSTALL: NO NVME DISK (V1 IS NVME ONLY)");
        return;
    }
    if (part_probe(&dev, &table) != 0) {
        out_line("INSTALL: NO PARTITION TABLE ON NVME");
        return;
    }
    if (streq_ci(line, "install") || streq_ci(line, "INSTALL")) {
        out_line("INSTALL PARTITIONS ON NVME:");
        for (i = 0; i < table.count; i++) {
            char buf[96];
            size_t m = 0;
            const char *pre = "  PART ";
            size_t k = 0;
            while (pre[k]) buf[m++] = pre[k++];
            buf[m++] = (char)('0' + i % 10);
            buf[m++] = ' ';
            { const char *nm = table.entries[i].name;
              k = 0; while (nm[k] && m + 1 < sizeof(buf)) buf[m++] = nm[k++]; }
            if (guid_is_esp(table.entries[i].type_guid)) {
                const char *esp = " [ESP]";
                k = 0; while (esp[k] && m + 1 < sizeof(buf)) buf[m++] = esp[k++];
            }
            buf[m] = 0;
            out_line(buf);
        }
        out_line("INSTALL PARTITION <N> ERASE-PARTITION");
        out_line("INSTALL DISK ERASE");
        return;
    }
    if (starts_ci(line, "install partition ")) {
        const char *rest = line + 18;
        int idx = -1, esp_index = -1;
        uint32_t img_len = 0, payload_len = 0;
        const part_entry_t *t, *esp;
        if (rest[0] >= '0' && rest[0] <= '9') idx = rest[0] - '0';
        if (idx < 0 || idx >= table.count ||
            !starts_ci(rest + 1, " ERASE-PARTITION")) {
            out_line("USAGE: INSTALL PARTITION <N> ERASE-PARTITION");
            return;
        }
        t = &table.entries[idx];
        if (!load_verified(&dev, &table, 1, &img_len, &esp_index)) return;
        esp = &table.entries[esp_index];
        /* Refuse ESP and the partition holding the image ESP;
         * running-OS partition is the one named FisixOS if any. */
        if (!ii_partition_range_ok(img_len, t->first_lba,
                t->last_lba - t->first_lba + 1, 512,
                idx == esp_index, idx == esp_index,
                guid_is_esp(t->type_guid), 0)) {
            out_line("INSTALL: REFUSED (ESP/IMAGE/TOO SMALL) - NOTHING WRITTEN");
            return;
        }
        if (!write_verify(&dev, t->first_lba, img_len)) return;
        /* ESP assignment from verified image payload. */
        if (fat_read_file(os_img, img_len, "EFI/BOOT/BOOTX64.EFI",
                          os_payload, sizeof(os_payload),
                          &payload_len) != FAT_OK) {
            out_line("INSTALL: PAYLOAD BOOTLOADER MISSING - ESP UNTOUCHED");
            return;
        }
        { uint64_t esp_bytes = (esp->last_lba - esp->first_lba + 1) * 512ULL;
          ii_fisixcfg_t cfg;
          char cfg_text[512];
          size_t cfg_len = 0;
          if (esp_bytes > OS_ESP_CAP ||
              block_read_bytes(&dev, esp->first_lba * 512ULL,
                               os_esp_img, (size_t)esp_bytes) != 0) {
              out_line("INSTALL: ESP READ FAILED");
              return;
          }
          (void)fat_mkdir(os_esp_img, (size_t)esp_bytes, "EFI");
          (void)fat_mkdir(os_esp_img, (size_t)esp_bytes, "EFI/FISIXOS");
          if (fat_write_file(os_esp_img, (size_t)esp_bytes,
                             "EFI/FISIXOS/BOOTX64.EFI", os_payload,
                             payload_len) != FAT_OK) {
              out_line("INSTALL: ESP WRITE FAILED - NOT FLUSHED");
              return;
          }
          guid_ascii(t->unique_guid, cfg.partition_guid,
                     sizeof(cfg.partition_guid));
          { const char *kp = "\\KERNEL.BIN"; size_t k = 0;
            while (kp[k] && k + 1 < sizeof(cfg.kernel_path)) {
                cfg.kernel_path[k] = kp[k]; k++;
            }
            cfg.kernel_path[k] = 0; }
          if (ii_fisixcfg_serialize(&cfg, cfg_text, sizeof(cfg_text),
                                    &cfg_len) == 0)
              (void)fat_write_file(os_esp_img, (size_t)esp_bytes,
                                   "EFI/FISIXOS/FISIXOS.JSON",
                                   (const uint8_t *)cfg_text,
                                   (uint32_t)cfg_len);
          if (block_write_bytes(&dev, esp->first_lba * 512ULL,
                                os_esp_img, (size_t)esp_bytes) != 0 ||
              block_flush(&dev) != 0) {
              out_line("INSTALL: ESP FLUSH FAILED");
              return;
          }
        }
        out_line("INSTALL: DONE - EFI/FISIXOS/BOOTX64.EFI ASSIGNED");
        out_line("BOOTORDER UNCHANGED (OPT-IN IS IN BOOTLOADER)");
        return;
    }
    if (starts_ci(line, "install disk ERASE")) {
        uint32_t img_len = 0;
        int esp_index = -1;
        /* Whole-disk from the running OS would erase itself:
         * refuse when any partition looks like FisixOS/ESP with
         * our image, which is the normal running case. */
        out_line("INSTALL: WHOLE-DISK FROM RUNNING OS REFUSED");
        out_line("USE BOOTLOADER INSTALLER FOR WHOLE DISK");
        (void)img_len; (void)esp_index;
        return;
    }
    out_line("USAGE: INSTALL | INSTALL PARTITION <N> ERASE-PARTITION");
}
