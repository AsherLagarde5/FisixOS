/*
 * install_image.h -- pure verification/planning logic for the FisixOS
 * prebuilt installer images.
 *
 * The installer never copies itself while running.  The build produces
 * INSTALL.IMG (whole-disk GPT image with one ESP) and PARTITION.IMG
 * (bare FAT32 filesystem) via OSC/tools/make_install_image.py; the UEFI
 * installer loads an image into RAM, verifies it with the functions
 * here, and only then raw-writes it to the target.  All BlockIO / file
 * I/O stays in the caller: everything in this module is pure logic over
 * caller-owned buffers, freestanding-compatible (stdint/stddef only,
 * no malloc, no printf), so it can run in the UEFI installer and in
 * host tests unchanged.
 *
 * Error convention: functions returning int status return II_OK (0) on
 * success or a negative II_ERR_* code.  The *_ok eligibility predicates
 * return 1 (eligible) or 0 (refuse).
 */
#ifndef FISIXOS_INSTALL_IMAGE_H
#define FISIXOS_INSTALL_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#define II_OK                 0
#define II_ERR_NULL          (-1)  /* required pointer was NULL          */
#define II_ERR_TOO_SMALL     (-2)  /* buffer/image below minimum size    */
#define II_ERR_MBR           (-3)  /* protective MBR missing/invalid     */
#define II_ERR_GPT_SIGNATURE (-4)  /* "EFI PART" signature missing       */
#define II_ERR_GPT_CRC       (-5)  /* GPT header CRC mismatch            */
#define II_ERR_ENTRIES_CRC   (-6)  /* GPT partition entries CRC mismatch */
#define II_ERR_NO_ESP        (-7)  /* no EFI System Partition entry      */
#define II_ERR_BOUNDS        (-8)  /* a range runs outside the image     */
#define II_ERR_HASH_MISMATCH (-9)  /* SHA-256 != expected digest         */
#define II_ERR_HEX           (-10) /* malformed hex digest               */
#define II_ERR_OVERFLOW      (-11) /* output buffer too small            */
#define II_ERR_FORMAT        (-12) /* malformed FISIXOS.JSON             */
#define II_ERR_TARGET        (-13) /* target too small / would be clobbered */

/* ------------------------------------------------------------------ */
/* SHA-256                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t h[8];
    uint64_t len;        /* total message bytes fed so far */
    uint8_t buf[64];     /* partial block                  */
    size_t buf_len;      /* valid bytes in buf (0..63)     */
} ii_sha256_t;

void ii_sha256_init(ii_sha256_t *ctx);
void ii_sha256_update(ii_sha256_t *ctx, const void *data, size_t len);
void ii_sha256_final(ii_sha256_t *ctx, uint8_t out[32]);

/* One-shot digest.  data may be NULL only when len is 0. */
void ii_sha256(const void *data, size_t len, uint8_t out[32]);

/*
 * Parse a SHA-256 hex digest, e.g. the first field of a
 * "<hex>  INSTALL.IMG" .sha256 sidecar.  Leading whitespace is skipped;
 * exactly 64 hex digits (either case) are read and anything after them
 * is ignored.  Returns II_OK or II_ERR_HEX / II_ERR_NULL.
 */
int ii_sha256_hex_parse(const char *hex, uint8_t out[32]);

/* CRC-32 (IEEE 802.3, reflected, as used by GPT). */
uint32_t ii_crc32(const uint8_t *data, size_t len);

/* ------------------------------------------------------------------ */
/* GPT validation over a RAM image                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t image_bytes;    /* size of the validated image        */
    uint64_t esp_first_lba;  /* first LBA of the ESP partition     */
    uint64_t esp_last_lba;   /* last LBA of the ESP (inclusive)    */
    uint32_t sector_size;    /* logical sector size (512)          */
} ii_gpt_info_t;

/*
 * Validate a whole-disk image held in RAM: protective MBR (0x55AA and a
 * 0xEE entry), primary and backup GPT header signature / revision 1.0 /
 * header CRC, partition-entries CRC for both copies, and an EFI System
 * Partition (type GUID C12A7328-F81F-11D2-BA4B-00A0C93EC93B) whose
 * range lies inside the image.  Assumes 512-byte logical sectors, which
 * is what make_install_image.py emits.  On success *out (if non-NULL)
 * describes the image and its ESP.  Writes nothing.
 */
int ii_gpt_validate(const uint8_t *img, size_t len, ii_gpt_info_t *out);

/*
 * Verify an image before writing it anywhere: SHA-256 first, then GPT
 * validation.  On II_ERR_HASH_MISMATCH (or any error) the caller must
 * write nothing to the target.
 */
int ii_image_check(const uint8_t *img, size_t len,
                   const uint8_t expected_sha256[32], ii_gpt_info_t *out);

/* ------------------------------------------------------------------ */
/* Target eligibility (pure logic; caller supplies the facts)          */
/* ------------------------------------------------------------------ */

/*
 * Whole-disk install: eligible only when the target is at least as
 * large as the image and is neither the disk the installer booted from
 * nor the install media itself.  Returns 1 if eligible, else 0.
 */
int ii_target_ok(uint64_t image_bytes, uint64_t target_bytes,
                 int is_boot_disk, int is_install_media);

/*
 * Single-partition install of PARTITION.IMG into an existing partition
 * [part_first_lba, part_first_lba + part_sectors).  Refuses the running
 * OS partition and install media unconditionally.  An ESP target is
 * refused unless esp_only_mode is set (the explicit "write only into
 * this ESP" mode); conversely esp_only_mode refuses non-ESP targets.
 * The image must fit inside the partition; ranges that overflow 64-bit
 * arithmetic are refused.  Returns 1 if eligible, else 0.
 */
int ii_partition_range_ok(uint64_t image_bytes, uint64_t part_first_lba,
                          uint64_t part_sectors, uint32_t sector_size,
                          int is_running_os, int is_install_media,
                          int is_esp, int esp_only_mode);

/* ------------------------------------------------------------------ */
/* GPT backup relocation for a larger target disk                       */
/* ------------------------------------------------------------------ */

/*
 * After raw-writing INSTALL.IMG to a disk larger than the image, the
 * GPT backup header/entries still sit at the image's end instead of
 * the disk's end.  This produces corrected buffers for the caller to
 * write via BlockIO:
 *
 *   out_primary_header  -> LBA 1
 *   out_backup_entries  -> target_sectors - 1 - entries_len/512
 *                          (target_sectors - 33 for the standard
 *                          128-entry / 16 KiB entries array)
 *   out_backup_header   -> target_sectors - 1
 *
 * primary_header is the current 512-byte primary header and entries
 * the current partition-entries array (entries_len a multiple of 512);
 * both are validated (signature, header CRC, entries CRC) before use.
 * Alternate LBA and last-usable LBA are updated for the target size
 * and all CRCs recomputed.  The ESP partition itself is NOT grown:
 * space beyond it stays unallocated.  Refuses (II_ERR_TARGET) a target
 * so small that the backup structures would overlap a partition.
 */
int ii_gpt_make_relocated(const uint8_t *primary_header,
                          const uint8_t *entries, size_t entries_len,
                          uint64_t target_sectors,
                          uint8_t *out_primary_header,
                          uint8_t *out_backup_header,
                          uint8_t *out_backup_entries);

/* ------------------------------------------------------------------ */
/* BootOrder prepend (opt-in "boot FisixOS first")                     */
/* ------------------------------------------------------------------ */

/*
 * Build a new BootOrder with new_entry first, preserving every
 * existing entry after it in its original order.  If new_entry is
 * already present it is moved to the front (no duplicate).  This is
 * pure logic: the caller reads/writes the UEFI variables, and only
 * when the user explicitly opted in.  out may alias existing.
 * Returns II_OK, II_ERR_NULL, or II_ERR_OVERFLOW when out_cap is too
 * small (nothing is written then).  *out_count receives the result
 * length on success.
 */
int ii_bootorder_prepend(const uint16_t *existing, size_t count,
                         uint16_t new_entry, uint16_t *out,
                         size_t out_cap, size_t *out_count);

/*
 * Format a Boot#### variable name: "Boot" plus four uppercase hex
 * digits, NUL-terminated (needs cap >= 9).  Returns II_OK,
 * II_ERR_NULL, or II_ERR_OVERFLOW.
 */
int ii_boot_entry_name(uint16_t n, char *out, size_t cap);

/* ------------------------------------------------------------------ */
/* FISIXOS.JSON config (written into the existing ESP)                 */
/* ------------------------------------------------------------------ */

/*
 * Points the ESP-resident bootloader at the FisixOS partition:
 *   {"version":1,"partition_guid":"<canonical GUID>",
 *    "kernel_path":"\\KERNEL.BIN"}
 * partition_guid is the GPT unique partition GUID in canonical
 * 8-4-4-4-12 hex form; kernel_path is an absolute EFI-style path with
 * backslashes on that partition.
 */
typedef struct {
    char partition_guid[64];
    char kernel_path[128];
} ii_fisixcfg_t;

/*
 * Serialize cfg as compact JSON into out (NUL-terminated when cap
 * allows).  *out_len, if non-NULL, receives the JSON length excluding
 * the NUL.  Validates cfg first.  Returns II_OK, II_ERR_NULL,
 * II_ERR_FORMAT (invalid guid/path), or II_ERR_OVERFLOW.
 */
int ii_fisixcfg_serialize(const ii_fisixcfg_t *cfg, char *out, size_t cap,
                          size_t *out_len);

/*
 * Strict bounded parse: input at most 1024 bytes, a single JSON object
 * with exactly the keys "version" (integer 1), "partition_guid" and
 * "kernel_path" (strings), in any order, no duplicates or unknown
 * keys, no trailing garbage.  String escapes \" \\ \/ \b \f \n \r \t
 * and \u00XX (ASCII only) are understood.  The GUID must be canonical
 * and the kernel path absolute.  Returns II_OK, II_ERR_NULL, or
 * II_ERR_FORMAT.
 */
int ii_fisixcfg_parse(const char *text, size_t len, ii_fisixcfg_t *out);

#endif /* FISIXOS_INSTALL_IMAGE_H */
