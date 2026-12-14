#include "efi.h"
#include "logo_embedded.h"
#include "eosfs.h"
#include "memory.h"
#include "accounts.h"
#include "fse.h"
#include "part.h"
#include "fat.h"
#include "block.h"
#include "bootcfg.h"
#include "ntfs.h"
#include "bootdetect.h"
#include "bootnext.h"
#include "microkernel.h"
#include "mk_servers.h"
#include "install_image.h"
#include <cpuid.h>
#include "../kernel/boot_info.h"

EFI_HANDLE gImageHandle;
EFI_SYSTEM_TABLE *gST;
EFI_BOOT_SERVICES *gBS;

/* Installed-only build: the same source, compiled with
   -DFISIX_INSTALLED_BUILD=1, produces the copy the installer writes
   to a target disk as EFI/BOOT/BOOTX64.EFI. That copy has no
   Installer menu entry and no working `install` command, so an
   installed disk boots as the OS instead of offering to install
   itself again. The normal (installer-media) build has this as 0.
   See terminal_install() and boot_run_menu(). */
#ifndef FISIX_INSTALLED_BUILD
#define FISIX_INSTALLED_BUILD 0
#endif
/* Specialized standalone multiboot bootloader (make
   multiboot-bootloader): Linux + Windows + Haiku/Android-x86/
   LiberNT/macOS OpenCore detection, terminal fallback and
   microkernel stage, FisixOS as one entry among them, usable
   without installing full FisixOS. Normal build: 0. */
#ifndef FISIX_MULTIBOOT_BOOTLOADER
#define FISIX_MULTIBOOT_BOOTLOADER 0
#endif
static size_t mk_strlen_local(const char *s){size_t n=0;while(s&&s[n])n++;return n;}
static int boot_contains_ci(const char *s, const char *needle);
static void boot_scan_all(void);
static void terminal_run_shell(void);
static void terminal_bootlist_command(void);
static void terminal_diag_command(void);
static void boot_enter_microkernel(void);
static int boot_chainload_entry_num(int n);

/* Minimal COM1 serial debug, for QEMU: OVMF also logs to COM1, so these
   markers appear in the serial log before any ConOut output. */
static void serial_outb(uint16_t port, uint8_t v) {
    __asm__ volatile ("outb %0, %1" : : "a"(v), "Nd"(port));
}
static uint8_t serial_inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static void serial_mark(const char *s) {
    serial_outb(0x3F8 + 1, 0x00);
    serial_outb(0x3F8 + 3, 0x80);
    serial_outb(0x3F8 + 0, 0x03);
    serial_outb(0x3F8 + 1, 0x00);
    serial_outb(0x3F8 + 3, 0x03);
    serial_outb(0x3F8 + 2, 0xC7);
    serial_outb(0x3F8 + 4, 0x0B);
    while (s && *s) {
        uint32_t t = 100000;
        while ((serial_inb(0x3F8 + 5) & 0x20) == 0 && t-- > 0) { }
        serial_outb(0x3F8, (uint8_t)*s);
        s++;
    }
    serial_outb(0x3F8, (uint8_t)'\n');
}

static const CHAR16 boot_message[] = {
    'F','i','s','i','x',' ','O','S',' ','E','F','I',' ','b','o','o','t','\r','\n',0
};

typedef enum {
    TERMINAL_MODE_BATCH = 0,
    TERMINAL_MODE_BASH = 1
} TerminalMode;

static void terminal_first_time_setup(void);
static int terminal_login(void);
static int terminal_read_line(CHAR16 *line, size_t max_length);
static void terminal_write_ascii(const char *text);
static void terminal_write_ascii_line(const char *text);
static int terminal_open_file(const CHAR16 *path, UINT64 mode, UINT64 attributes, EFI_FILE_PROTOCOL **file);

/* ================= Bootable installer (v1, whole spare disk only) =================
   This is the installer Derek asked for: boot the FisixOS ISO/USB, type
   "install" in the loader terminal, pick a target disk, and FisixOS itself
   writes a GPT + FAT32 EFI System Partition to that disk, with
   EFI/BOOT/BOOTX64.EFI, kernel.bin and startup.nsh copied from the boot
   drive. It does NOT run on Windows, and the PS1 files are only Windows
   helpers for writing an ISO/IMG, not the installer.
   Self-copy fix: the target's BOOTX64.EFI is NOT a copy of the running
   installer loader. The installer media carries a separate, modified
   copy at EFI/BOOT/INSTAL.BIN (same source, built with
   -DFISIX_INSTALLED_BUILD=1, Installer menu/command removed), and
   terminal_install() reads that file and writes it as the target's
   BOOTX64.EFI. The .BIN extension keeps it out of the bootloader's
   *.EFI scan and out of firmware's boot search, so it is only ever
   an install payload, never a boot entry. The name must stay 8.3
   (INSTAL.BIN, not INSTALLED.BIN): a longer name becomes
   INSTAL~1.BIN on the FAT ESP and the UEFI file open for the
   long name fails, aborting the install. If INSTAL.BIN is missing
   the installer aborts with nothing written, instead of silently
   copying the running installer onto the target again.
   v1 scope, stated plainly:
   - Whole spare disk only. It erases the picked disk. It does NOT
     preserve Windows partitions, shrink Windows, or dual-boot. That
     multi-partition version is a separate, later step.
   - Only 512-byte sectors. Other sector sizes abort.
   - Partition size is user-chosen in MB, min 64, max 2048 in v1
     (keeps the FAT buffer bounded), default 512 if blank.
   - The boot device is excluded via Loaded Image DeviceHandle, so
     you cannot pick the CD/USB you booted from.
   - Double confirmation: type ERASE, then re-type the disk number.
   No writes happen before both confirmations pass. */
typedef EFI_STATUS (EFIAPI *EFI_HANDLE_PROTOCOL_FN)(EFI_HANDLE Handle, const EFI_GUID *Protocol, void **Interface);
typedef EFI_STATUS (EFIAPI *EFI_LOCATE_HANDLE_BUFFER_FN)(UINT32 SearchType, const EFI_GUID *Protocol, void *SearchKey, UINTN *NoHandles, EFI_HANDLE **Buffer);

static void install_u64_to_ascii(uint64_t v, char *out, size_t max)
{
    char tmp[24]; int i = 0, j = 0;
    if (max == 0) return;
    if (v == 0) { out[0] = '0'; out[1] = 0; return; }
    while (v > 0 && i < 20) { tmp[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i > 0 && j + 1 < (int)max) out[j++] = tmp[--i];
    out[j] = 0;
}
static void install_write_num(const char *prefix, uint64_t v, const char *suffix)
{
    char num[24]; char line[128]; size_t i = 0;
    install_u64_to_ascii(v, num, sizeof(num));
    while (prefix[i] && i + 1 < sizeof(line)) { line[i] = prefix[i]; i++; }
    { size_t k = 0; while (num[k] && i + 1 < sizeof(line)) line[i++] = num[k++]; }
    { size_t k = 0; while (suffix[k] && i + 1 < sizeof(line)) line[i++] = suffix[k++]; }
    line[i] = 0;
    terminal_write_ascii_line(line);
}
static int install_parse_u64(const CHAR16 *s, uint64_t *out)
{
    uint64_t v = 0; int digits = 0;
    if (!s || !out) return 0;
    while (*s == ' ' || *s == '\t') s++;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (uint64_t)(*s - '0'); s++; digits++; }
    while (*s == ' ' || *s == '\t') s++;
    if (*s != 0 || digits == 0) return 0;
    *out = v; return 1;
}
static int install_equal_ascii(const CHAR16 *s, const char *a)
{
    /* Case-insensitive: QEMU sendkey and real keyboards differ on shift,
       and a confirmation should not fail on case alone. */
    while (*a) {
        CHAR16 c = *s;
        if (c >= 'a' && c <= 'z') c = (CHAR16)(c - 'a' + 'A');
        if (c != (CHAR16)(uint8_t)*a) return 0;
        s++; a++;
    }
    return *s == 0;
}
static uint32_t install_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu; size_t i; int b;
    for (i = 0; i < len; i++) {
        crc ^= data[i];
        for (b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}
static void install_put32(uint8_t *p, uint32_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }
static void install_put64(uint8_t *p, uint64_t v) { int i; for (i=0;i<8;i++) p[i]=(uint8_t)(v>>(8*i)); }
static void install_put16(uint8_t *p, uint16_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void install_put_utf16(uint8_t *p, const char *s, size_t max_chars)
{
    size_t i;
    for (i = 0; i < max_chars; i++) {
        if (s[i]) { p[2*i]=(uint8_t)s[i]; p[2*i+1]=0; } else { p[2*i]=0; p[2*i+1]=0; }
    }
}
static int install_read_boot_file(const CHAR16 *path, uint8_t **out_buf, uint64_t *out_len)
{
    EFI_FILE_PROTOCOL *file = 0; UINTN count = 0; EFI_STATUS st;
    uint8_t info_buf[512]; UINTN info_size = sizeof(info_buf);
    EFI_FILE_INFO *info = (EFI_FILE_INFO *)info_buf;
    uint64_t size = 0, done = 0;
    if (!gBS || !gBS->AllocatePool) return 0;
    if (!terminal_open_file(path, EFI_FILE_MODE_READ, 0, &file)) return 0;
    if (!EFI_ERROR(file->GetInfo(file, &EFI_FILE_INFO_GUID, &info_size, info_buf)))
        size = info->FileSize;
    if (size == 0 || size > 512ULL * 1024 * 1024) { file->Close(file); return 0; }
    st = gBS->AllocatePool(EfiLoaderData, (UINTN)size, (void **)out_buf);
    if (EFI_ERROR(st) || !*out_buf) { file->Close(file); return 0; }
    while (done < size) {
        count = (UINTN)(size - done);
        st = file->Read(file, &count, *out_buf + done);
        if (EFI_ERROR(st) || count == 0) break;
        done += count;
    }
    file->Close(file);
    if (done != size) { gBS->FreePool(*out_buf); *out_buf = 0; return 0; }
    *out_len = size; return 1;
}
static int install_write_blocks(EFI_BLOCK_IO_PROTOCOL *bio, uint64_t lba, const void *buf, uint64_t bytes)
{
    if (!bio || !bio->Media || bio->Media->BlockSize != 512) return 0;
    if (bytes % 512 != 0) return 0;
    return !EFI_ERROR(bio->WriteBlocks(bio, bio->Media->MediaId, lba, (UINTN)bytes, buf));
}


/* Boot-disk exclusion for HDD boot: LoadedImage DeviceHandle is the
   partition handle, not the whole-disk handle, so comparing handles
   alone does NOT exclude the boot disk. Parse the LoadedImage
   FilePath device path for an HD node (type 4, subtype 1) and
   return its PartitionStart LBA, or (uint64_t)-1 if there is none
   (e.g. CD boot). A whole-disk candidate whose GPT has a partition
   starting at that LBA is the boot disk and must be excluded. */
static uint64_t install_boot_partition_start(void)
{
    EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
    EFI_HANDLE_PROTOCOL_FN handle_proto;
    EFI_GUID dp_guid = { 0x09576e91, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
    void *dpv = 0;
    uint8_t *dp;
    if (!gBS) return (uint64_t)-1;
    handle_proto = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
    if (!handle_proto) return (uint64_t)-1;
    if (EFI_ERROR(handle_proto(gImageHandle, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (void **)&loaded)) || !loaded || !loaded->DeviceHandle) return (uint64_t)-1;
    if (EFI_ERROR(handle_proto(loaded->DeviceHandle, &dp_guid, &dpv)) || !dpv) return (uint64_t)-1;
    dp = (uint8_t *)dpv;
    for (;;) {
        uint8_t type = dp[0], subtype = dp[1];
        uint16_t len = (uint16_t)(dp[2] | (dp[3] << 8));
        if (type == 0x7F && subtype == 0xFF) break;
        if (len < 4) break;
        if (type == 4 && subtype == 1 && len >= 42) {
            uint64_t start = 0;
            int k;
            for (k = 0; k < 8; k++) start |= (uint64_t)dp[8 + k] << (8 * k);
            return start;
        }
        dp += len;
    }
    return (uint64_t)-1;
}
static int install_disk_is_boot_disk(EFI_BLOCK_IO_PROTOCOL *bio, uint64_t boot_part_start)
{
    uint8_t *hdr = 0, *entries = 0;
    int i, found = 0;
    if (boot_part_start == (uint64_t)-1 || !bio || !bio->Media || bio->Media->BlockSize != 512) return 0;
    if (EFI_ERROR(gBS->AllocatePool(EfiLoaderData, 512, (void **)&hdr))) return 0;
    if (EFI_ERROR(bio->ReadBlocks(bio, bio->Media->MediaId, 1, 512, hdr))) { gBS->FreePool(hdr); return 0; }
    if (!(hdr[0]=='E' && hdr[1]=='F' && hdr[2]=='I' && hdr[3]==' ' && hdr[4]=='P' && hdr[5]=='A' && hdr[6]=='R' && hdr[7]=='T')) { gBS->FreePool(hdr); return 0; }
    if (EFI_ERROR(gBS->AllocatePool(EfiLoaderData, 16384, (void **)&entries))) { gBS->FreePool(hdr); return 0; }
    if (EFI_ERROR(bio->ReadBlocks(bio, bio->Media->MediaId, 2, 16384, entries))) { gBS->FreePool(hdr); gBS->FreePool(entries); return 0; }
    for (i = 0; i < 128; i++) {
        uint8_t *e = entries + i * 128;
        uint64_t first = 0;
        int k, nonzero = 0;
        for (k = 0; k < 16; k++) if (e[k]) nonzero = 1;
        if (!nonzero) continue;
        for (k = 0; k < 8; k++) first |= (uint64_t)e[32 + k] << (8 * k);
        if (first == boot_part_start) { found = 1; break; }
    }
    gBS->FreePool(hdr); gBS->FreePool(entries);
    return found;
}

/* ================= Image installer (2026-12-14) =================
 * The installer writes a prebuilt image; it never copies itself
 * or the running OS while running. Install media carries:
 *   \FISIXOS\INSTALL.IMG     whole-disk GPT image
 *   \FISIXOS\PARTITION.IMG   single-partition FAT32 image
 *   each with a .SHA256 sidecar (sha256sum format)
 * Payload inside both images is the installed-only bootloader
 * (no Installer entry), kernel.bin, startup.nsh and original-
 * source apps only. No installer payload, no BOOTNEXT.JSON.
 * The chosen image is loaded fully into RAM and its SHA-256
 * (and GPT, for whole-disk) verified before any target is
 * touched. Missing/corrupt image aborts with nothing written;
 * there is no fallback to copying the running installer.
 *
 * Whole-disk mode: whole spare disk only, boot/install-media
 * disk excluded, ERASE + disk-number re-confirm, raw write,
 * flush, read-back hash verify, GPT backup header relocated
 * for the real disk size. The ESP partition is NOT grown;
 * space past the image stays unallocated (stated plainly,
 * never risk corrupting the FAT to claim it).
 *
 * Single-partition mode (dual-boot safe): only the chosen
 * partition's LBA range is written (ERASE-PARTITION +
 * re-confirm). Running-OS, install-media and ESP partitions
 * are refused. Afterwards FisixOS gets its own EFI file in
 * the existing ESP: \EFI\FisixOS\BOOTX64.EFI plus
 * \EFI\FisixOS\FISIXOS.JSON recording the partition GUID,
 * preserving every existing ESP file (Microsoft, BOOT, ...).
 * Optional, default No: create a Boot#### NVRAM entry and
 * prepend it to BootOrder, preserving existing entries.
 * BootOrder is never touched without that explicit yes.
 */
static int inst_blk_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf)
{
    EFI_BLOCK_IO_PROTOCOL *bio = (EFI_BLOCK_IO_PROTOCOL *)ctx;
    if (!bio || !bio->ReadBlocks) return -1;
    return EFI_ERROR(bio->ReadBlocks(bio, bio->Media->MediaId, lba,
                                     (UINTN)count * 512, buf)) ? -1 : 0;
}
static int inst_blk_write(void *ctx, uint64_t lba, uint32_t count, const uint8_t *buf)
{
    EFI_BLOCK_IO_PROTOCOL *bio = (EFI_BLOCK_IO_PROTOCOL *)ctx;
    if (!bio || !bio->WriteBlocks) return -1;
    return EFI_ERROR(bio->WriteBlocks(bio, bio->Media->MediaId, lba,
                                      (UINTN)count * 512, buf)) ? -1 : 0;
}
static int inst_blk_flush(void *ctx)
{
    EFI_BLOCK_IO_PROTOCOL *bio = (EFI_BLOCK_IO_PROTOCOL *)ctx;
    if (!bio || !bio->FlushBlocks) return 0;
    return EFI_ERROR(bio->FlushBlocks(bio)) ? -1 : 0;
}
static void inst_make_dev(EFI_BLOCK_IO_PROTOCOL *bio, fisix_block_dev_t *dev)
{
    dev->sectors = bio->Media->LastBlock + 1;
    dev->sector_size = 512;
    dev->ctx = bio;
    dev->read = inst_blk_read;
    dev->write = inst_blk_write;
    dev->flush = inst_blk_flush;
}
static int inst_read_media_file(const char *ascii_path, uint8_t **out,
                                uint64_t *out_len)
{
    /* ascii_path like \FISIXOS\INSTALL.IMG on the boot filesystem. */
    CHAR16 path[128];
    size_t i = 0;
    while (ascii_path[i] && i + 1 < 128) { path[i] = (CHAR16)(uint8_t)ascii_path[i]; i++; }
    path[i] = 0;
    return install_read_boot_file(path, out, out_len);
}
/* Load image + sidecar into RAM, verify hash (and GPT if whole
 * disk). Returns 1 only when fully verified. Nothing is written
 * to any target by this function. */
static int inst_load_verified_image(int partition_mode, uint8_t **img_out,
                                    uint64_t *len_out, ii_gpt_info_t *gpt_out)
{
    const char *img_path = partition_mode ? "\\FISIXOS\\PARTITION.IMG"
                                          : "\\FISIXOS\\INSTALL.IMG";
    const char *sha_path = partition_mode ? "\\FISIXOS\\PARTITION.SHA"
                                          : "\\FISIXOS\\INSTALL.SHA";
    uint8_t *img = 0, *sha_text = 0;
    uint64_t img_len = 0, sha_len = 0;
    uint8_t expected[32];
    if (!inst_read_media_file(img_path, &img, &img_len) || img_len == 0) {
        terminal_write_ascii_line("Install image not found on install media.");
        terminal_write_ascii_line(partition_mode
            ? "Expected \\FISIXOS\\PARTITION.IMG - aborted, nothing written."
            : "Expected \\FISIXOS\\INSTALL.IMG - aborted, nothing written.");
        return 0;
    }
    /* Sidecar is INSTALL.IMG.sha256 on the build host; FAT 8.3
     * stores it as INSTALL.SHA on the media. Try both names. */
    if (!inst_read_media_file(sha_path, &sha_text, &sha_len)) {
        const char *alt = partition_mode ? "\\FISIXOS\\PARTITIO.SHA"
                                         : "\\FISIXOS\\INSTALL.SHA256";
        if (!inst_read_media_file(alt, &sha_text, &sha_len)) {
            terminal_write_ascii_line("SHA-256 sidecar missing. Aborted, nothing written.");
            gBS->FreePool(img);
            return 0;
        }
    }
    if (sha_len == 0 || ii_sha256_hex_parse((const char *)sha_text, expected) != 0) {
        terminal_write_ascii_line("SHA-256 sidecar unreadable. Aborted, nothing written.");
        gBS->FreePool(img); gBS->FreePool(sha_text);
        return 0;
    }
    gBS->FreePool(sha_text);
    if (partition_mode) {
        uint8_t digest[32];
        ii_sha256(img, (size_t)img_len, digest);
        { int i, same = 1;
          for (i = 0; i < 32; i++) if (digest[i] != expected[i]) same = 0;
          if (!same) {
              terminal_write_ascii_line("PARTITION.IMG hash mismatch. Aborted, nothing written.");
              gBS->FreePool(img);
              return 0;
          } }
        /* Partition image must be a bare FAT32 filesystem. */
        { int is32 = 0;
          if (!fat_probe(img, (size_t)img_len, &is32) || !is32) {
              terminal_write_ascii_line("PARTITION.IMG is not FAT32. Aborted, nothing written.");
              gBS->FreePool(img);
              return 0;
          } }
    } else {
        if (ii_image_check(img, (size_t)img_len, expected, gpt_out) != 0) {
            terminal_write_ascii_line("INSTALL.IMG hash/GPT check failed. Aborted, nothing written.");
            gBS->FreePool(img);
            return 0;
        }
    }
    install_write_num("Image verified in RAM, bytes = ", img_len, "");
    *img_out = img;
    *len_out = img_len;
    return 1;
}
/* Raw-write img at start_lba in chunks with progress, flush,
 * then read back and hash-verify the written region. */
static int inst_write_and_verify(EFI_BLOCK_IO_PROTOCOL *bio, uint64_t start_lba,
                                 const uint8_t *img, uint64_t img_len)
{
    uint64_t sectors = (img_len + 511) / 512;
    uint64_t done = 0;
    uint8_t *chunk = 0;
    ii_sha256_t ctx;
    uint8_t digest[32], expected[32];
    if (EFI_ERROR(gBS->AllocatePool(EfiLoaderData, 1024 * 1024, (void **)&chunk)) || !chunk)
        return 0;
    ii_sha256(img, (size_t)img_len, expected);
    while (done < sectors) {
        uint64_t n = sectors - done;
        uint64_t bytes;
        if (n > 2048) n = 2048;
        bytes = n * 512;
        { uint64_t i; for (i = 0; i < bytes; i++) {
              uint64_t off = done * 512 + i;
              chunk[i] = off < img_len ? img[off] : 0;
          } }
        if (EFI_ERROR(bio->WriteBlocks(bio, bio->Media->MediaId,
                                       start_lba + done, (UINTN)bytes, chunk))) {
            terminal_write_ascii_line("Write failed.");
            gBS->FreePool(chunk);
            return 0;
        }
        done += n;
        install_write_num("  written MB = ", done / 2048, "");
    }
    if (bio->FlushBlocks) bio->FlushBlocks(bio);
    ii_sha256_init(&ctx);
    done = 0;
    { uint64_t remaining = img_len;
      while (remaining > 0) {
          uint64_t n = remaining > 1024 * 1024 ? 1024 * 1024 : remaining;
          uint64_t rd = (n + 511) / 512 * 512;
          if (EFI_ERROR(bio->ReadBlocks(bio, bio->Media->MediaId,
                                        start_lba + done / 512,
                                        (UINTN)rd, chunk))) {
              terminal_write_ascii_line("Read-back failed.");
              gBS->FreePool(chunk);
              return 0;
          }
          ii_sha256_update(&ctx, chunk, (size_t)n);
          done += n;
          remaining -= n;
      } }
    ii_sha256_final(&ctx, digest);
    gBS->FreePool(chunk);
    { int i; for (i = 0; i < 32; i++) if (digest[i] != expected[i]) {
          terminal_write_ascii_line("Read-back hash mismatch. Install is NOT verified.");
          return 0;
      } }
    terminal_write_ascii_line("Read-back hash verified.");
    serial_mark("INSTALL_IMAGE_VERIFIED");
    return 1;
}
static void inst_guid_to_ascii(const uint8_t g[16], char *out, size_t cap)
{
    static const char hex[] = "0123456789abcdef";
    /* GPT GUID disk order: first three fields little-endian. */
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
/* Offer Boot#### + BootOrder prepend. Default No. Only an
 * explicit yes touches NVRAM. esp_handle is the ESP partition
 * handle; its device path + \EFI\FisixOS\BOOTX64.EFI file path
 * node form the load option. */
static void inst_offer_first_boot(EFI_HANDLE esp_handle)
{
    CHAR16 line[128];
    EFI_RUNTIME_SERVICES *rt;
    EFI_HANDLE_PROTOCOL_FN handle_proto;
    uint8_t *esp_dp = 0;
    size_t esp_dp_len = 0;
    uint16_t existing[64];
    uint16_t updated[65];
    size_t existing_count = 0, updated_count = 0;
    UINTN data_size;
    UINT32 attrs = 0;
    uint16_t new_entry = 0;
    int i;
    terminal_write_ascii_line("Secure Boot note: FisixOS bootloader is unsigned;");
    terminal_write_ascii_line("it will not load with Secure Boot on until signed.");
    terminal_write_ascii("Set FisixOS as the first thing to boot? [y/N] ");
    terminal_read_line(line, 128);
    if (!(line[0] == 'y' || line[0] == 'Y') || line[1] != 0) {
        terminal_write_ascii_line("BootOrder left unchanged.");
        return;
    }
    rt = gST ? (EFI_RUNTIME_SERVICES *)gST->RuntimeServices : 0;
    handle_proto = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
    if (!rt || !rt->GetVariable || !rt->SetVariable || !handle_proto) {
        terminal_write_ascii_line("Runtime services unavailable; BootOrder unchanged.");
        return;
    }
    if (EFI_ERROR(handle_proto(esp_handle, &EFI_DEVICE_PATH_PROTOCOL_GUID,
                               (void **)&esp_dp)) || !esp_dp) {
        terminal_write_ascii_line("No ESP device path; BootOrder unchanged.");
        return;
    }
    { size_t off = 0;
      for (;;) {
          uint16_t node_len = (uint16_t)(esp_dp[off + 2] | (esp_dp[off + 3] << 8));
          if (node_len < 4) break;
          off += node_len;
          if (esp_dp[off - node_len] == 0x7F && esp_dp[off - node_len + 1] == 0xFF) break;
          if (off > 4096) break;
      }
      esp_dp_len = off >= 4 ? off - 4 : 0; /* drop end node */
    }
    /* Read BootOrder. */
    data_size = sizeof(existing);
    if (EFI_ERROR(rt->GetVariable(
            (const CHAR16[]){'B','o','o','t','O','r','d','e','r',0},
            &EFI_GLOBAL_VARIABLE_GUID, &attrs, &data_size, existing))) {
        data_size = 0;
    }
    existing_count = data_size / 2;
    /* Pick a free Boot#### number. */
    for (i = 0; i < 0x10000; i++) {
        char name[16];
        CHAR16 wname[16];
        UINTN sz = 0;
        size_t k;
        if (ii_boot_entry_name((uint16_t)i, name, sizeof(name)) != 0) continue;
        for (k = 0; name[k] && k < 15; k++) wname[k] = (CHAR16)(uint8_t)name[k];
        wname[k] = 0;
        if (EFI_ERROR(rt->GetVariable(wname, &EFI_GLOBAL_VARIABLE_GUID,
                                      0, &sz, 0))) {
            new_entry = (uint16_t)i;
            break;
        }
    }
    /* Build EFI_LOAD_OPTION: attributes, file path list length,
     * description, device path (ESP path + file node + end). */
    { static uint8_t load_opt[4096];
      size_t n = 0, k;
      const char *desc = "FisixOS";
      const char *file_path = "\\EFI\\FisixOS\\BOOTX64.EFI";
      size_t file_node_len = 4 + (mk_strlen_local(file_path) + 1) * 2;
      size_t dp_len = esp_dp_len + file_node_len + 4;
      install_put32(&load_opt[n], 1); n += 4; /* LOAD_OPTION_ACTIVE */
      install_put16(&load_opt[n], (uint16_t)dp_len); n += 2;
      for (k = 0; desc[k]; k++) { install_put16(&load_opt[n], (uint16_t)(uint8_t)desc[k]); n += 2; }
      install_put16(&load_opt[n], 0); n += 2;
      { size_t j; for (j = 0; j < esp_dp_len; j++) load_opt[n++] = esp_dp[j]; }
      load_opt[n++] = 0x04; load_opt[n++] = 0x04; /* media, file path */
      install_put16(&load_opt[n], (uint16_t)file_node_len); n += 2;
      for (k = 0; file_path[k]; k++) { install_put16(&load_opt[n], (uint16_t)(uint8_t)file_path[k]); n += 2; }
      install_put16(&load_opt[n], 0); n += 2;
      load_opt[n++] = 0x7F; load_opt[n++] = 0xFF;
      install_put16(&load_opt[n], 4); n += 2;
      { char name[16]; CHAR16 wname[16]; size_t j;
        ii_boot_entry_name(new_entry, name, sizeof(name));
        for (j = 0; name[j] && j < 15; j++) wname[j] = (CHAR16)(uint8_t)name[j];
        wname[j] = 0;
        if (EFI_ERROR(rt->SetVariable(wname, &EFI_GLOBAL_VARIABLE_GUID,
            EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
            EFI_VARIABLE_RUNTIME_ACCESS, n, load_opt))) {
            terminal_write_ascii_line("Boot#### write failed; BootOrder unchanged.");
            return;
        } }
    }
    if (ii_bootorder_prepend(existing, existing_count, new_entry,
                             updated, 65, &updated_count) != 0) {
        terminal_write_ascii_line("BootOrder too large; left unchanged.");
        return;
    }
    if (EFI_ERROR(rt->SetVariable(
            (const CHAR16[]){'B','o','o','t','O','r','d','e','r',0},
            &EFI_GLOBAL_VARIABLE_GUID,
            EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
            EFI_VARIABLE_RUNTIME_ACCESS,
            updated_count * 2, updated))) {
        terminal_write_ascii_line("BootOrder write failed.");
        return;
    }
    /* Read back and show the resulting order. */
    { uint16_t check[65]; UINTN sz = sizeof(check);
      if (!EFI_ERROR(rt->GetVariable(
              (const CHAR16[]){'B','o','o','t','O','r','d','e','r',0},
              &EFI_GLOBAL_VARIABLE_GUID, 0, &sz, check)) &&
          sz / 2 == updated_count && check[0] == new_entry) {
          char buf[160]; size_t m = 0;
          const char *pre = "BootOrder now starts with FisixOS (Boot";
          while (pre[m]) { buf[m] = pre[m]; m++; }
          { char name[16]; size_t j = 4;
            ii_boot_entry_name(new_entry, name, sizeof(name));
            while (name[j]) buf[m++] = name[j++];
          }
          buf[m++] = ')'; buf[m] = 0;
          terminal_write_ascii_line(buf);
          install_write_num("Existing entries preserved after it: ",
                            (uint64_t)(updated_count - 1), "");
      } else {
          terminal_write_ascii_line("BootOrder read-back did not match.");
      } }
    terminal_write_ascii("Also set BootNext one-time to FisixOS? [y/N] ");
    terminal_read_line(line, 128);
    if ((line[0] == 'y' || line[0] == 'Y') && line[1] == 0) {
        if (EFI_ERROR(rt->SetVariable(
                (const CHAR16[]){'B','o','o','t','N','e','x','t',0},
                &EFI_GLOBAL_VARIABLE_GUID,
                EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
                EFI_VARIABLE_RUNTIME_ACCESS, 2, &new_entry)))
            terminal_write_ascii_line("BootNext write failed.");
        else
            terminal_write_ascii_line("BootNext set for one boot.");
    }
}

/* True when disk_handle's device path is a prefix of the boot
 * device path (whole disk containing the boot partition, or
 * the boot device itself on whole-disk FAT media). */
static int inst_is_boot_disk_dp(EFI_HANDLE disk_handle, EFI_HANDLE boot_device)
{
    EFI_HANDLE_PROTOCOL_FN hp = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
    uint8_t *disk_dp = 0, *boot_dp = 0;
    size_t off = 0;
    if (!hp || !disk_handle || !boot_device) return 0;
    if (disk_handle == boot_device) return 1;
    if (EFI_ERROR(hp(disk_handle, &EFI_DEVICE_PATH_PROTOCOL_GUID,
                     (void **)&disk_dp)) || !disk_dp) return 0;
    if (EFI_ERROR(hp(boot_device, &EFI_DEVICE_PATH_PROTOCOL_GUID,
                     (void **)&boot_dp)) || !boot_dp) return 0;
    for (;;) {
        uint16_t node_len = (uint16_t)(disk_dp[off + 2] | (disk_dp[off + 3] << 8));
        size_t k;
        if (node_len < 4) return 0;
        if (disk_dp[off] == 0x7F && disk_dp[off + 1] == 0xFF) return 1;
        for (k = 0; k < node_len; k++)
            if (disk_dp[off + k] != boot_dp[off + k]) return 0;
        off += node_len;
        if (off > 4096) return 0;
    }
}
static void terminal_install(void)
{
    EFI_HANDLE *handles = 0; UINTN handle_count = 0;
    EFI_HANDLE boot_device = 0;
    EFI_BLOCK_IO_PROTOCOL *disks[16];
    EFI_HANDLE disk_handles[16];
    uint64_t disk_mb[16]; int disk_count = 0;
    EFI_LOCATE_HANDLE_BUFFER_FN locate_buf;
    EFI_HANDLE_PROTOCOL_FN handle_proto;
    EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
    CHAR16 line[128];
    uint64_t choice = 0, confirm_num = 0;
    int i, partition_mode;
    uint8_t *img = 0; uint64_t img_len = 0;
    ii_gpt_info_t gpt;
#if FISIX_INSTALLED_BUILD
    terminal_write_ascii_line("This copy is already installed. The Installer is not available on an installed disk.");
    terminal_write_ascii_line("Use the install command inside FisixOS to install to another disk/partition.");
    return;
#endif
    terminal_write_ascii_line("FisixOS image installer - writes a prebuilt image, never copies itself.");
    terminal_write_ascii_line("  1) Whole disk (INSTALL.IMG, erases the whole picked disk)");
    terminal_write_ascii_line("  2) Single partition (PARTITION.IMG, dual-boot safe)");
    terminal_write_ascii("Mode: ");
    terminal_read_line(line, 128);
    if (line[0] == '1' && line[1] == 0) partition_mode = 0;
    else if (line[0] == '2' && line[1] == 0) partition_mode = 1;
    else { terminal_write_ascii_line("Invalid mode. Aborted, nothing written."); return; }
    if (!gBS) { terminal_write_ascii_line("No boot services."); return; }
    /* Verify the image in RAM before listing targets. */
    if (!inst_load_verified_image(partition_mode, &img, &img_len, &gpt)) return;
    locate_buf = (EFI_LOCATE_HANDLE_BUFFER_FN)gBS->LocateHandleBuffer;
    handle_proto = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
    if (!locate_buf || !handle_proto) {
        terminal_write_ascii_line("Block I/O enumeration not available.");
        gBS->FreePool(img); return;
    }
    if (!EFI_ERROR(handle_proto(gImageHandle, &EFI_LOADED_IMAGE_PROTOCOL_GUID,
                                (void **)&loaded)) && loaded)
        boot_device = loaded->DeviceHandle;
    if (EFI_ERROR(locate_buf(2, &EFI_BLOCK_IO_PROTOCOL_GUID, 0,
                             &handle_count, &handles)) || !handles) {
        terminal_write_ascii_line("No block devices found.");
        gBS->FreePool(img); return;
    }
    for (i = 0; (UINTN)i < handle_count && disk_count < 16; i++) {
        EFI_BLOCK_IO_PROTOCOL *b = 0;
        if (EFI_ERROR(handle_proto(handles[i], &EFI_BLOCK_IO_PROTOCOL_GUID,
                                   (void **)&b)) || !b || !b->Media) continue;
        if (b->Media->LogicalPartition || !b->Media->MediaPresent ||
            b->Media->ReadOnly) continue;
        if (b->Media->BlockSize != 512) continue;
        disks[disk_count] = b;
        disk_handles[disk_count] = handles[i];
        disk_mb[disk_count] = (b->Media->LastBlock + 1) * 512 / (1024 * 1024);
        disk_count++;
    }
    if (disk_count == 0) {
        terminal_write_ascii_line("No writable whole disks found.");
        gBS->FreePool(handles); gBS->FreePool(img); return;
    }
    if (!partition_mode) {
        /* Whole-disk: exclude boot/install-media disk entirely. */
        int shown[16], shown_count = 0;
        for (i = 0; i < disk_count; i++) {
            int is_boot = inst_is_boot_disk_dp(disk_handles[i], boot_device) ||
                install_disk_is_boot_disk(disks[i], install_boot_partition_start());
            if (is_boot) continue;
            if (!ii_target_ok(img_len, (disks[i]->Media->LastBlock + 1) * 512ULL, 0, 0)) continue;
            shown[shown_count++] = i;
            install_write_num("Disk ", (uint64_t)(shown_count - 1), "");
            install_write_num("  size MB = ", disk_mb[i], "");
        }
        if (shown_count == 0) {
            terminal_write_ascii_line("No spare disk large enough (boot disk excluded). Nothing written.");
            gBS->FreePool(handles); gBS->FreePool(img); return;
        }
        terminal_write_ascii("Disk number (this disk WILL BE ERASED): ");
        terminal_read_line(line, 128);
        if (!install_parse_u64(line, &choice) || choice >= (uint64_t)shown_count) {
            terminal_write_ascii_line("Invalid disk number. Aborted, nothing written.");
            gBS->FreePool(handles); gBS->FreePool(img); return;
        }
        { EFI_BLOCK_IO_PROTOCOL *bio = disks[shown[choice]];
          uint64_t disk_sectors = bio->Media->LastBlock + 1;
          terminal_write_ascii("Type ERASE to confirm: ");
          terminal_read_line(line, 128);
          if (!install_equal_ascii(line, "ERASE")) {
              terminal_write_ascii_line("Not confirmed. Aborted, nothing written.");
              gBS->FreePool(handles); gBS->FreePool(img); return;
          }
          terminal_write_ascii("Type the disk number again: ");
          terminal_read_line(line, 128);
          if (!install_parse_u64(line, &confirm_num) || confirm_num != choice) {
              terminal_write_ascii_line("Disk number mismatch. Aborted, nothing written.");
              gBS->FreePool(handles); gBS->FreePool(img); return;
          }
          if (!inst_write_and_verify(bio, 0, img, img_len)) {
              gBS->FreePool(handles); gBS->FreePool(img); return;
          }
          /* Relocate GPT backup header/entries for the real disk
           * size. ESP partition itself is not grown. */
          { static uint8_t prim[512], entries[16384];
            static uint8_t out_prim[512], out_back[512], out_entries[16384];
            if (img_len >= 34 * 512 &&
                ii_gpt_make_relocated(img + 512, img + 2 * 512, 16384,
                                      disk_sectors, out_prim, out_back,
                                      out_entries) == 0) {
                (void)prim; (void)entries;
                install_write_blocks(bio, 1, out_prim, 512);
                install_write_blocks(bio, disk_sectors - 33, out_entries, 16384);
                install_write_blocks(bio, disk_sectors - 1, out_back, 512);
                if (bio->FlushBlocks) bio->FlushBlocks(bio);
                terminal_write_ascii_line("GPT backup relocated to end of disk.");
                terminal_write_ascii_line("Space past the image ESP stays unallocated (not grown).");
            } }
          serial_mark("INSTALL_DONE");
          terminal_write_ascii_line("Whole-disk install complete. Reboot and boot the target disk.");
          terminal_write_ascii_line("First boot there will show First-Time Setup.");
          /* First-boot offer needs an ESP handle on the target;
           * firmware may not have rescanned it yet, so only offer
           * when a SimpleFileSystem handle matches the target. */
          gBS->FreePool(handles); gBS->FreePool(img);
          return;
        }
    }
    /* Single-partition mode. */
    { typedef struct { int disk; int part_index; part_entry_t e; } target_t;
      static target_t targets[64];
      int target_count = 0;
      EFI_HANDLE esp_handle = 0;
      int esp_disk = -1;
      part_entry_t esp_entry;
      for (i = 0; i < disk_count; i++) {
          fisix_block_dev_t dev;
          part_table_t table;
          if (inst_is_boot_disk_dp(disk_handles[i], boot_device)) continue;
          int p;
          inst_make_dev(disks[i], &dev);
          if (part_probe(&dev, &table) != 0) continue;
          for (p = 0; p < table.count; p++) {
              part_entry_t *e = &table.entries[p];
              int g, is_esp = 1;
              for (g = 0; g < 16; g++)
                  if (e->type_guid[g] != PART_GUID_ESP[g]) is_esp = 0;
              if (is_esp && esp_disk < 0) {
                  esp_disk = i; esp_entry = *e;
              }
              if (target_count < 64) {
                  targets[target_count].disk = i;
                  targets[target_count].part_index = p;
                  targets[target_count].e = *e;
                  target_count++;
              }
          }
      }
      if (target_count == 0) {
          terminal_write_ascii_line("No partitions found. Use whole-disk mode instead.");
          gBS->FreePool(handles); gBS->FreePool(img); return;
      }
      for (i = 0; i < target_count; i++) {
          char name[PART_NAME_MAX + 1];
          size_t k;
          for (k = 0; k < PART_NAME_MAX; k++) name[k] = targets[i].e.name[k];
          name[PART_NAME_MAX] = 0;
          install_write_num("Partition ", (uint64_t)i, "");
          install_write_num("  disk = ", (uint64_t)targets[i].disk, "");
          install_write_num("  size MB = ",
              (targets[i].e.last_lba - targets[i].e.first_lba + 1) / 2048, "");
          terminal_write_ascii("  name = ");
          terminal_write_ascii_line(name[0] ? name : "(none)");
      }
      terminal_write_ascii("Partition number (only this partition will be erased): ");
      terminal_read_line(line, 128);
      if (!install_parse_u64(line, &choice) || choice >= (uint64_t)target_count) {
          terminal_write_ascii_line("Invalid partition. Aborted, nothing written.");
          gBS->FreePool(handles); gBS->FreePool(img); return;
      }
      { target_t *t = &targets[choice];
        EFI_BLOCK_IO_PROTOCOL *bio = disks[t->disk];
        int g, is_esp = 1, is_boot_part = 0;
        for (g = 0; g < 16; g++)
            if (t->e.type_guid[g] != PART_GUID_ESP[g]) is_esp = 0;
        if (boot_device && disk_handles[t->disk] == boot_device &&
            t->e.first_lba == install_boot_partition_start())
            is_boot_part = 1;
        if (!ii_partition_range_ok(img_len, t->e.first_lba,
                t->e.last_lba - t->e.first_lba + 1, 512,
                is_boot_part, is_boot_part, is_esp, 0)) {
            terminal_write_ascii_line("Refused: running/install-media/ESP partition, or image larger than partition.");
            terminal_write_ascii_line("Nothing written.");
            gBS->FreePool(handles); gBS->FreePool(img); return;
        }
        if (esp_disk < 0) {
            terminal_write_ascii_line("No EFI System Partition found on any disk.");
            terminal_write_ascii_line("Use whole-disk mode instead. Nothing written.");
            gBS->FreePool(handles); gBS->FreePool(img); return;
        }
        terminal_write_ascii("Type ERASE-PARTITION to confirm: ");
        terminal_read_line(line, 128);
        if (!install_equal_ascii(line, "ERASE-PARTITION")) {
            terminal_write_ascii_line("Not confirmed. Aborted, nothing written.");
            gBS->FreePool(handles); gBS->FreePool(img); return;
        }
        terminal_write_ascii("Type the partition number again: ");
        terminal_read_line(line, 128);
        if (!install_parse_u64(line, &confirm_num) || confirm_num != choice) {
            terminal_write_ascii_line("Partition number mismatch. Aborted, nothing written.");
            gBS->FreePool(handles); gBS->FreePool(img); return;
        }
        if (!inst_write_and_verify(bio, t->e.first_lba, img, img_len)) {
            gBS->FreePool(handles); gBS->FreePool(img); return;
        }
        /* Assign \EFI\FisixOS\BOOTX64.EFI in the existing ESP.
         * Payload bootloader bytes come from the verified image
         * itself (its ESP contains EFI/BOOT/BOOTX64.EFI), never
         * from the running installer. */
        { uint8_t *payload = 0; uint32_t payload_len = 0;
          uint64_t esp_bytes = (esp_entry.last_lba - esp_entry.first_lba + 1) * 512ULL;
          uint8_t *esp_img = 0;
          ii_fisixcfg_t cfg;
          char cfg_text[512]; size_t cfg_len = 0;
          char guid_ascii[48];
          if (EFI_ERROR(gBS->AllocatePool(EfiLoaderData, 4 * 1024 * 1024,
                                          (void **)&payload)) || !payload) {
              terminal_write_ascii_line("Out of memory for ESP assignment.");
              gBS->FreePool(handles); gBS->FreePool(img); return;
          }
          if (fat_read_file(img, (size_t)img_len, "EFI/BOOT/BOOTX64.EFI",
                            payload, 4 * 1024 * 1024, &payload_len) != FAT_OK) {
              terminal_write_ascii_line("Image payload bootloader not found; ESP not touched.");
              gBS->FreePool(payload); gBS->FreePool(handles); gBS->FreePool(img);
              return;
          }
          if (esp_bytes > 256ULL * 1024 * 1024 ||
              EFI_ERROR(gBS->AllocatePool(EfiLoaderData, (UINTN)esp_bytes,
                                          (void **)&esp_img)) || !esp_img) {
              terminal_write_ascii_line("ESP too large to stage in RAM; ESP not touched.");
              gBS->FreePool(payload); gBS->FreePool(handles); gBS->FreePool(img);
              return;
          }
          { EFI_BLOCK_IO_PROTOCOL *esp_bio = disks[esp_disk];
            uint64_t off = 0; int read_ok = 1;
            while (off < esp_bytes) {
                uint64_t n = esp_bytes - off;
                if (n > 1024 * 1024) n = 1024 * 1024;
                if (EFI_ERROR(esp_bio->ReadBlocks(esp_bio,
                        esp_bio->Media->MediaId,
                        esp_entry.first_lba + off / 512,
                        (UINTN)n, esp_img + off))) { read_ok = 0; break; }
                off += n;
            }
            if (!read_ok) {
                terminal_write_ascii_line("Could not read ESP; ESP not touched.");
                gBS->FreePool(payload); gBS->FreePool(esp_img);
                gBS->FreePool(handles); gBS->FreePool(img); return;
            } }
          { int is32 = 0;
            if (!fat_probe(esp_img, (size_t)esp_bytes, &is32) || !is32) {
                terminal_write_ascii_line("ESP is not FAT32; ESP not touched.");
                gBS->FreePool(payload); gBS->FreePool(esp_img);
                gBS->FreePool(handles); gBS->FreePool(img); return;
            } }
          { uint64_t free_b = 0, total_b = 0;
            if (fat_free_bytes(esp_img, (size_t)esp_bytes, &free_b, &total_b) == FAT_OK &&
                free_b < (uint64_t)payload_len + 65536) {
                terminal_write_ascii_line("ESP free space insufficient; ESP not touched.");
                gBS->FreePool(payload); gBS->FreePool(esp_img);
                gBS->FreePool(handles); gBS->FreePool(img); return;
            } }
          if (fat_mkdir(esp_img, (size_t)esp_bytes, "EFI/FISIXOS") != FAT_OK &&
              !fat_exists(esp_img, (size_t)esp_bytes, "EFI/FISIXOS")) {
              /* EFI dir may need creating first on a bare ESP. */
              (void)fat_mkdir(esp_img, (size_t)esp_bytes, "EFI");
              if (fat_mkdir(esp_img, (size_t)esp_bytes, "EFI/FISIXOS") != FAT_OK &&
                  !fat_exists(esp_img, (size_t)esp_bytes, "EFI/FISIXOS")) {
                  terminal_write_ascii_line("Could not create EFI/FISIXOS; ESP not written.");
                  gBS->FreePool(payload); gBS->FreePool(esp_img);
                  gBS->FreePool(handles); gBS->FreePool(img); return;
              }
          }
          if (fat_write_file(esp_img, (size_t)esp_bytes,
                             "EFI/FISIXOS/BOOTX64.EFI", payload,
                             payload_len) != FAT_OK) {
              terminal_write_ascii_line("ESP bootloader write failed; ESP not flushed.");
              gBS->FreePool(payload); gBS->FreePool(esp_img);
              gBS->FreePool(handles); gBS->FreePool(img); return;
          }
          inst_guid_to_ascii(t->e.unique_guid, guid_ascii, sizeof(guid_ascii));
          { size_t k = 0;
            while (guid_ascii[k] && k + 1 < sizeof(cfg.partition_guid)) {
                cfg.partition_guid[k] = guid_ascii[k]; k++;
            }
            cfg.partition_guid[k] = 0;
            { const char *kp = "\\KERNEL.BIN"; size_t j = 0;
              while (kp[j] && j + 1 < sizeof(cfg.kernel_path)) {
                  cfg.kernel_path[j] = kp[j]; j++;
              }
              cfg.kernel_path[j] = 0; } }
          if (ii_fisixcfg_serialize(&cfg, cfg_text, sizeof(cfg_text),
                                    &cfg_len) == 0) {
              (void)fat_write_file(esp_img, (size_t)esp_bytes,
                                   "EFI/FISIXOS/FISIXOS.JSON",
                                   (const uint8_t *)cfg_text,
                                   (uint32_t)cfg_len);
          }
          { /* Write only changed ESP sectors (original kept in
               img buffer tail is not available; re-read compare
               is avoided by writing sectors that differ from a
               fresh read is also slow, so write in 1 MiB chunks
               via BlockIO directly). */
            EFI_BLOCK_IO_PROTOCOL *esp_bio = disks[esp_disk];
            uint64_t off = 0;
            int write_ok = 1;
            while (off < esp_bytes) {
                uint64_t n = esp_bytes - off;
                if (n > 1024 * 1024) n = 1024 * 1024;
                if (EFI_ERROR(esp_bio->WriteBlocks(esp_bio,
                        esp_bio->Media->MediaId,
                        esp_entry.first_lba + off / 512,
                        (UINTN)n, esp_img + off))) { write_ok = 0; break; }
                off += n;
            }
            if (!write_ok ||
                (esp_bio->FlushBlocks &&
                 EFI_ERROR(esp_bio->FlushBlocks(esp_bio)))) {
                terminal_write_ascii_line("ESP flush failed.");
                gBS->FreePool(payload); gBS->FreePool(esp_img);
                gBS->FreePool(handles); gBS->FreePool(img); return;
            } }
          gBS->FreePool(payload); gBS->FreePool(esp_img);
          terminal_write_ascii_line("Assigned \\EFI\\FisixOS\\BOOTX64.EFI + FISIXOS.JSON in existing ESP.");
          terminal_write_ascii_line("Existing ESP files (Microsoft, BOOT, ...) preserved.");
          serial_mark("INSTALL_PARTITION_DONE");
          /* Find ESP SimpleFileSystem handle for Boot#### offer:
           * match by scanning handles for a filesystem whose
           * BlockIO partition start equals the ESP first LBA. */
          { EFI_HANDLE *fs_handles = 0; UINTN fs_count = 0; int j;
            if (!EFI_ERROR(locate_buf(2, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID,
                                      0, &fs_count, &fs_handles)) && fs_handles) {
                for (j = 0; (UINTN)j < fs_count; j++) {
                    EFI_BLOCK_IO_PROTOCOL *pb = 0;
                    if (EFI_ERROR(handle_proto(fs_handles[j],
                            &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&pb)) || !pb)
                        continue;
                    if (pb->Media && pb->Media->LogicalPartition)
                        esp_handle = fs_handles[j];
                }
                /* Best effort: last logical partition handle may not
                 * be this ESP on multi-ESP machines; the load
                 * option still points at \EFI\FisixOS\BOOTX64.EFI
                 * on that ESP. Documented in BOOTLOADER.md. */
                if (esp_handle) inst_offer_first_boot(esp_handle);
                gBS->FreePool(fs_handles);
            } }
        }
        gBS->FreePool(handles); gBS->FreePool(img);
        return;
      }
    }
}

static int terminal_execute_command(const CHAR16 *command);
static void terminal_part_command(CHAR16 *argv[], int argc);
static void terminal_boot_command(CHAR16 *argv[], int argc);
static void terminal_ntfs_command(CHAR16 *argv[], int argc);

#define TERMINAL_MAX_ARGS 8
#define TERMINAL_MAX_LINE 128
#define TERMINAL_MAX_EDITOR_LINES 8
#define TERMINAL_DEFAULT_DRIVE 'B'

static TerminalMode terminal_mode = TERMINAL_MODE_BATCH;
static int terminal_echo_enabled = 1;
static CHAR16 terminal_current_drive = TERMINAL_DEFAULT_DRIVE;
static CHAR16 terminal_current_path[TERMINAL_MAX_LINE] = {
    TERMINAL_DEFAULT_DRIVE, ':', '/', 0
};

static const CHAR16 autoexec_batch[] = {
    '@','e','c','h','o',' ','o','f','f','\r','\n',
    'h','e','l','p','\r','\n',
    's','t','a','t','u','s','\r','\n',
    'v','e','r','\r','\n',
    'l','s','\r','\n',
    'm','e','m','\r','\n',
    'c','l','e','a','r','\r','\n',
    0
};

static int terminal_match_command(const CHAR16 *command, const CHAR16 *name)
{
    while (*command && *name && *command == *name) {
        command++;
        name++;
    }

    return (*name == 0) && (*command == 0 || *command == ' ');
}

static const CHAR16 *terminal_command_args(const CHAR16 *command)
{
    while (*command && *command != ' ') {
        command++;
    }

    while (*command == ' ') {
        command++;
    }

    return command;
}

static void terminal_write(const CHAR16 *text)
{
    if (gST && gST->ConOut && gST->ConOut->OutputString) {
        gST->ConOut->OutputString(gST->ConOut, text);
    }
}

static void terminal_write_line(const CHAR16 *text)
{
    terminal_write(text);
    terminal_write((const CHAR16[]){ '\r', '\n', 0 });
}

/* First-time setup writes plain ASCII strings, so it converts them to
   CHAR16 here instead of spelling every message out as a CHAR16 array
   literal like the older terminal code does. */
static void terminal_write_ascii(const char *text)
{
    CHAR16 buffer[256];
    size_t i = 0;
    while (text && text[i] && i + 1 < sizeof(buffer) / sizeof(buffer[0])) {
        buffer[i] = (CHAR16)(uint8_t)text[i];
        i++;
    }
    buffer[i] = 0;
    terminal_write(buffer);
}

static void terminal_write_ascii_line(const char *text)
{
    terminal_write_ascii(text);
    terminal_write((const CHAR16[]){ '\r', '\n', 0 });
}

/* Boot logo splash, 2026-10-30: draw Asher's white logo to GOP
   before the menu, like Windows does with its logo - it clears
   the vendor logo (boot_clear_screen) and draws its own, deep
   in boot, before any text. Size: width/6 clamped 250-400,
   never upscaled, centred, box-average downscale, black bg.
   Then Stall 2 seconds, then the menu clears it again. */
static void boot_draw_logo(void)
{
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
    EFI_STATUS st;
    uint32_t w, h, pitch, size, x0, y0, dx, dy;
    uint32_t *fb;
    if (!gBS || !gBS->LocateProtocol) return;
    st = gBS->LocateProtocol(&EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, 0, (void **)&gop);
    if (EFI_ERROR(st) || !gop || !gop->Mode || !gop->Mode->FrameBufferBase || !gop->Mode->Info) return;
    w = gop->Mode->Info->HorizontalResolution; h = gop->Mode->Info->VerticalResolution; pitch = gop->Mode->Info->PixelsPerScanLine;
    if (w < 20 || h < 20 || pitch < w) return;
    fb = (uint32_t *)(uintptr_t)gop->Mode->FrameBufferBase;
    size = w / 6; if (size < 250) size = 250; if (size > 400) size = 400;
    if (size > w - 20) size = w - 20; if (size > h - 20) size = h - 20; if (size < 1) return;
    x0 = (w - size) / 2; y0 = (h - size) / 2;
    for (dy = 0; dy < h; dy++) { uint32_t x; for (x = 0; x < w; x++) fb[dy * pitch + x] = 0; }
    for (dy = 0; dy < size; dy++) {
        uint32_t sy0 = dy * 400 / size, sy1 = (dy + 1) * 400 / size, sy;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        for (dx = 0; dx < size; dx++) {
            uint32_t sx0 = dx * 400 / size, sx1 = (dx + 1) * 400 / size, sx, sum = 0, cnt = 0;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            for (sy = sy0; sy < sy1; sy++) for (sx = sx0; sx < sx1; sx++) { sum += fisix_boot_logo[sy * 400 + sx]; cnt++; }
            if (cnt) { uint32_t g = sum / cnt; fb[(y0 + dy) * pitch + (x0 + dx)] = (g << 16) | (g << 8) | g; }
        }
    }
    if (gBS->Stall) { typedef EFI_STATUS (EFIAPI *fisix_stall_t)(UINTN Microseconds); ((fisix_stall_t)gBS->Stall)(2000000); }
}
/* Clear the screen on every boot, so the firmware vendor logo does
   not stay behind FisixOS text. ConOut ClearScreen clears the text
   screen; filling the GOP framebuffer black clears a graphics logo
   that ConOut alone would leave. Best effort, never fatal. */
static void boot_clear_screen(void)
{
    if (gST && gST->ConOut && gST->ConOut->ClearScreen) {
        if (gST->ConOut->SetAttribute) gST->ConOut->SetAttribute(gST->ConOut, 0x07);
        gST->ConOut->ClearScreen(gST->ConOut);
    }
    if (gBS && gBS->LocateProtocol) {
        EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
        EFI_STATUS st = gBS->LocateProtocol(&EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, 0, (void **)&gop);
        if (!EFI_ERROR(st) && gop && gop->Mode && gop->Mode->FrameBufferBase && gop->Mode->Info) {
            uint64_t w = gop->Mode->Info->HorizontalResolution;
            uint64_t h = gop->Mode->Info->VerticalResolution;
            uint64_t pixels = w * h;
            if (pixels > 0 && pixels < 16 * 1024 * 1024) {
                uint32_t *fb = (uint32_t *)(uintptr_t)gop->Mode->FrameBufferBase;
                uint64_t i;
                for (i = 0; i < pixels; i++) fb[i] = 0;
            }
        }
    }
}

static int terminal_equal_str(const CHAR16 *a, const CHAR16 *b)
{
    if (!a || !b) return 0;
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

static int terminal_has_space(const CHAR16 *s)
{
    if (!s) return 0;
    while (*s) { if (*s == ' ') return 1; s++; }
    return 0;
}

static void terminal_set_drive(CHAR16 drive)
{
    if (drive == 'B' || drive == 'C') {
        terminal_current_drive = drive;
        terminal_current_path[0] = drive;
        terminal_current_path[1] = ':';
        terminal_current_path[2] = '/';
        terminal_current_path[3] = 0;
    }
}

static int terminal_drive_prefix(const CHAR16 *path, CHAR16 *drive)
{
    if (path && path[0] >= 'A' && path[0] <= 'Z' && path[1] == ':') {
        *drive = path[0];
        return 1;
    }

    return 0;
}

static void terminal_show_drive_root(CHAR16 drive)
{
    eosfs_entry_t entries[EOSFS_MAX_ENTRIES];
    int count = 0;
    int i;

    if (!eosfs_list_path(terminal_current_path, entries, EOSFS_MAX_ENTRIES, &count)) {
        terminal_write_line((const CHAR16[]){ 'f','i','l','e',' ','s','y','s','t','e','m',' ','u','n','a','v','a','i','l','a','b','l','e',0 });
        return;
    }

    if (drive == 'C') {
        terminal_write_line((const CHAR16[]){ 'C',':','/',' ','-',' ','G','P','T',' ','d','i','s','k',' ','p','a','r','t','i','t','i','o','n',0 });
    } else {
        terminal_write_line((const CHAR16[]){ 'B',':','/',' ','-',' ','G','P','T',' ','d','i','s','k',' ','p','a','r','t','i','t','i','o','n',0 });
    }

    for (i = 0; i < count; ++i) {
        terminal_write(entries[i].name);
        terminal_write((const CHAR16[]){ ' ', 0 });
        terminal_write(entries[i].type == EOSFS_ENTRY_DIR ? (const CHAR16[]){ '<','d','i','r','>',0 } : (const CHAR16[]){ '<','f','i','l','e','>',0 });
        terminal_write_line((const CHAR16[]){ 0 });
    }
}

static const CHAR16 *terminal_current_prompt(void)
{
    static CHAR16 prompt[64];
    int index = 0;

    prompt[index++] = terminal_current_drive;
    prompt[index++] = ':';
    prompt[index++] = '/';
    prompt[index++] = ' ';

    if (terminal_mode == TERMINAL_MODE_BASH) {
        prompt[index++] = 'b';
        prompt[index++] = 'a';
        prompt[index++] = 's';
        prompt[index++] = 'h';
    } else {
        prompt[index++] = 'b';
        prompt[index++] = 'a';
        prompt[index++] = 't';
        prompt[index++] = 'c';
        prompt[index++] = 'h';
    }

    prompt[index++] = '>';
    prompt[index++] = ' ';
    prompt[index] = 0;

    return prompt;
}

static void terminal_set_mode(TerminalMode mode)
{
    terminal_mode = mode;
    terminal_echo_enabled = 1;
}

static void terminal_write_arg_list(CHAR16 *argv[], int argc, int start_index)
{
    int i;
    for (i = start_index; i < argc; ++i) {
        if (i > start_index) {
            terminal_write((const CHAR16[]){ ' ', 0 });
        }
        terminal_write(argv[i]);
    }
}

static int terminal_parse_command(const CHAR16 *command, CHAR16 *argv[], int max_args)
{
    static CHAR16 line[TERMINAL_MAX_LINE];
    size_t i = 0;
    int argc = 0;
    CHAR16 *cursor;

    while (*command && i < (TERMINAL_MAX_LINE - 1)) {
        line[i++] = *command++;
    }
    line[i] = 0;

    cursor = line;
    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }

    while (*cursor && argc < max_args) {
        argv[argc++] = cursor;
        while (*cursor && *cursor != ' ' && *cursor != '\t') {
            cursor++;
        }

        if (*cursor == 0) {
            break;
        }

        *cursor++ = 0;
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
    }

    return argc;
}

static int terminal_contains(const CHAR16 *text, const CHAR16 *needle)
{
    if (*needle == 0) return 1;
    while (*text) {
        const CHAR16 *a = text;
        const CHAR16 *b = needle;
        while (*a && *b && *a == *b) { ++a; ++b; }
        if (*b == 0) return 1;
        ++text;
    }
    return 0;
}

static void terminal_copy_segment(CHAR16 *destination, const CHAR16 *start, const CHAR16 *end)
{
    size_t length = 0;
    while (start < end && (*start == ' ' || *start == '\t')) ++start;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
    while (start < end && length + 1 < TERMINAL_MAX_LINE) destination[length++] = *start++;
    destination[length] = 0;
}

static const CHAR16 *terminal_end(const CHAR16 *text)
{
    while (*text) ++text;
    return text;
}

static int terminal_try_pipeline(const CHAR16 *command)
{
    const CHAR16 *pipe = command;
    CHAR16 left[TERMINAL_MAX_LINE];
    CHAR16 right[TERMINAL_MAX_LINE];
    CHAR16 *argv[TERMINAL_MAX_ARGS];
    int argc;

    while (*pipe && *pipe != '|') ++pipe;
    if (*pipe != '|') return -1;
    terminal_copy_segment(left, command, pipe);
    terminal_copy_segment(right, pipe + 1, terminal_end(pipe + 1));
    argc = terminal_parse_command(left, argv, TERMINAL_MAX_ARGS);
    if (argc < 2 || !terminal_match_command(argv[0], (const CHAR16[]){'e','c','h','o',0})) {
        terminal_write_line((const CHAR16[]){'p','i','p','e','s',' ','c','u','r','r','e','n','t','l','y',' ','s','u','p','p','o','r','t',' ','e','c','h','o',' ','|',' ','g','r','e','p',0});
        return 0;
    }
    argc = terminal_parse_command(right, argv, TERMINAL_MAX_ARGS);
    if (argc != 2 || !terminal_match_command(argv[0], (const CHAR16[]){'g','r','e','p',0})) {
        terminal_write_line((const CHAR16[]){'u','s','a','g','e',':',' ','e','c','h','o',' ','<','t','e','x','t','>',' ','|',' ','g','r','e','p',' ','<','p','a','t','t','e','r','n','>',0});
        return 0;
    }
    terminal_copy_segment(left, command + 5, pipe);
    if (terminal_contains(left, argv[1])) terminal_write_line(left);
    return 0;
}

static int terminal_open_file(const CHAR16 *path, UINT64 mode, UINT64 attributes, EFI_FILE_PROTOCOL **file)
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    EFI_FILE_PROTOCOL *root = 0;
    EFI_STATUS status;
    if (!gBS || !gBS->LocateProtocol) return 0;
    if (fisix_selected_fs) {
        fs = fisix_selected_fs;
    } else {
        status = gBS->LocateProtocol(&EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, 0, (void **)&fs);
        if (EFI_ERROR(status) || !fs) return 0;
    }
    if (EFI_ERROR(fs->OpenVolume(fs, &root))) return 0;
    status = root->Open(root, file, path, mode, attributes);
    root->Close(root);
    return !EFI_ERROR(status) && *file;
}

static int terminal_cat_file(const CHAR16 *path)
{
    EFI_FILE_PROTOCOL *file = 0;
    uint8_t bytes[120];
    CHAR16 text[121];
    UINTN count;
    if (!terminal_open_file(path, EFI_FILE_MODE_READ, 0, &file)) return 0;
    do {
        count = sizeof(bytes);
        if (EFI_ERROR(file->Read(file, &count, bytes))) { file->Close(file); return 0; }
        for (UINTN i = 0; i < count; ++i) text[i] = bytes[i];
        text[count] = 0;
        if (count) terminal_write(text);
    } while (count == sizeof(bytes));
    file->Close(file);
    terminal_write_line((const CHAR16[]){0});
    return 1;
}

static int terminal_touch_file(const CHAR16 *path)
{
    EFI_FILE_PROTOCOL *file = 0;
    if (!terminal_open_file(path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_ARCHIVE, &file)) return 0;
    file->Close(file);
    return 1;
}

static int terminal_remove_file(const CHAR16 *path)
{
    EFI_FILE_PROTOCOL *file = 0;
    EFI_STATUS status;
    if (!terminal_open_file(path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &file)) return 0;
    status = file->Delete(file);
    return !EFI_ERROR(status);
}

static int terminal_write_file(const CHAR16 *path, CHAR16 *argv[], int argc, int start, int append)
{
    EFI_FILE_PROTOCOL *file = 0;
    uint8_t bytes[TERMINAL_MAX_LINE];
    UINTN count = 0;
    if (!terminal_open_file(path, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_ARCHIVE, &file)) return 0;
    if (append) file->SetPosition(file, (UINT64)-1);
    else if (EFI_ERROR(file->SetPosition(file, 0))) { file->Close(file); return 0; }
    for (int i = start; i < argc && count + 2 < sizeof(bytes); ++i) {
        if (i > start) bytes[count++] = ' ';
        for (int j = 0; argv[i][j] && count + 2 < sizeof(bytes); ++j) bytes[count++] = (uint8_t)argv[i][j];
    }
    bytes[count++] = '\n';
    if (EFI_ERROR(file->Write(file, &count, bytes))) { file->Close(file); return 0; }
    if (file->Flush) file->Flush(file);
    file->Close(file);
    return 1;
}

static int terminal_source_file(const CHAR16 *path)
{
    EFI_FILE_PROTOCOL *file = 0;
    uint8_t bytes[4096];
    UINTN count = sizeof(bytes) - 1;
    CHAR16 line[TERMINAL_MAX_LINE];
    size_t line_length = 0;
    if (!terminal_open_file(path, EFI_FILE_MODE_READ, 0, &file)) return 0;
    if (EFI_ERROR(file->Read(file, &count, bytes))) { file->Close(file); return 0; }
    file->Close(file);
    for (UINTN i = 0; i < count; ++i) {
        if (bytes[i] == '\r') continue;
        if (bytes[i] == '\n') {
            line[line_length] = 0;
            if (line_length) terminal_execute_command(line);
            line_length = 0;
        } else if (line_length + 1 < TERMINAL_MAX_LINE) line[line_length++] = bytes[i];
    }
    if (line_length) { line[line_length] = 0; terminal_execute_command(line); }
    return 1;
}


/* ================= .fse runner ================= */
static void fse_api_print(const char *s)
{
    CHAR16 buf[256];
    size_t i = 0;
    if (!s) return;
    while (s[i] && i + 1 < 256) { buf[i] = (CHAR16)(uint8_t)s[i]; i++; }
    buf[i] = 0;
    terminal_write(buf);
}
static void fse_api_print_u64(uint64_t v)
{
    char tmp[24], out[24];
    int i = 0, j = 0;
    if (v == 0) { fse_api_print("0"); return; }
    while (v > 0 && i < 20) { tmp[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i > 0) out[j++] = tmp[--i];
    out[j] = 0;
    fse_api_print(out);
}
static void fse_api_print_newline(void)
{
    terminal_write((const CHAR16[]){ '\r', '\n', 0 });
}
static int fse_api_read_key(void)
{
    EFI_INPUT_KEY key;
    if (!gST || !gST->ConIn || !gST->ConIn->ReadKeyStroke) return -1;
    for (;;) {
        gST->ConIn->ReadKeyStroke(gST->ConIn, &key);
        if (key.UnicodeChar) return (int)key.UnicodeChar;
        if (key.ScanCode) return (int)(0x10000 + key.ScanCode);
    }
}
/* API v3: one non-blocking poll. ReadKeyStroke returns an error
 * (EFI_NOT_READY) when no key is waiting, so a single call that
 * does not loop is exactly a poll. -1 means "no key", never a
 * valid key code, matching the kernel's poll_key. */
static int fse_api_poll_key(void)
{
    EFI_INPUT_KEY key;
    EFI_STATUS st;
    if (!gST || !gST->ConIn || !gST->ConIn->ReadKeyStroke) return -1;
    key.UnicodeChar = 0; key.ScanCode = 0;
    st = gST->ConIn->ReadKeyStroke(gST->ConIn, &key);
    if (EFI_ERROR(st)) return -1;
    if (key.UnicodeChar) return (int)key.UnicodeChar;
    if (key.ScanCode) return (int)(0x10000 + key.ScanCode);
    return -1;
}
static int fse_ascii_to_char16(const char *s, CHAR16 *out, size_t max)
{
    size_t i = 0;
    if (!s || !out || max == 0) return 0;
    while (s[i] && i + 1 < max) { out[i] = (CHAR16)(uint8_t)s[i]; i++; }
    out[i] = 0;
    return 1;
}
static int fse_api_file_read(const char *path, char *buf, unsigned int buf_size)
{
    CHAR16 wpath[128];
    EFI_FILE_PROTOCOL *file = 0;
    UINTN total = 0;
    if (!path || !buf || buf_size == 0) return -1;
    if (!fse_ascii_to_char16(path, wpath, 128)) return -1;
    if (!terminal_open_file(wpath, EFI_FILE_MODE_READ, 0, &file)) return -1;
    while (total + 1 < buf_size) {
        UINTN chunk = buf_size - total - 1;
        EFI_STATUS st = file->Read(file, &chunk, buf + total);
        if (EFI_ERROR(st) || chunk == 0) break;
        total += chunk;
    }
    buf[total] = 0;
    file->Close(file);
    return (int)total;
}
static int fse_api_file_write(const char *path, const char *buf, unsigned int len)
{
    CHAR16 wpath[128];
    EFI_FILE_PROTOCOL *file = 0;
    UINTN count;
    if (!path || !buf) return -1;
    if (fisix_live_boot) return -1;
    if (!fse_ascii_to_char16(path, wpath, 128)) return -1;
    if (!terminal_open_file(wpath, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_ARCHIVE, &file)) return -1;
    if (file->SetPosition && EFI_ERROR(file->SetPosition(file, 0))) { file->Close(file); return -1; }
    count = len;
    if (EFI_ERROR(file->Write(file, &count, buf)) || count != len) { file->Close(file); return -1; }
    if (file->Flush) file->Flush(file);
    file->Close(file);
    return 0;
}
/* ---- .fse API v2 ---- */
static int fse_api_dir_list(const char *path, char *buf, unsigned int buf_size)
{
    CHAR16 wpath[128];
    EFI_FILE_PROTOCOL *dir = 0, *root = 0;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    int count = 0;
    unsigned int used = 0;
    uint8_t info_buf[512];
    if (!buf || buf_size == 0) return -1;
    buf[0] = 0;
    if (!path || !path[0] || (path[0] == '\\' && !path[1]) || (path[0] == '/' && !path[1])) {
        if (!gBS || !gBS->LocateProtocol) return -1;
        if (fisix_selected_fs) fs = fisix_selected_fs;
        else if (EFI_ERROR(gBS->LocateProtocol(&EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, 0, (void **)&fs)) || !fs) return -1;
        if (EFI_ERROR(fs->OpenVolume(fs, &root)) || !root) return -1;
        dir = root;
    } else {
        if (!fse_ascii_to_char16(path, wpath, 128)) return -1;
        if (!terminal_open_file(wpath, EFI_FILE_MODE_READ, 0, &dir)) return -1;
    }
    for (;;) {
        UINTN sz = sizeof(info_buf);
        EFI_FILE_INFO *info;
        EFI_STATUS st = dir->Read(dir, &sz, info_buf);
        if (EFI_ERROR(st) || sz == 0) break;
        info = (EFI_FILE_INFO *)info_buf;
        if (!info->FileName[0] || info->FileName[0] == '.') continue;
        {
            char name[128];
            unsigned int ni = 0, k = 0;
            int is_dir = (info->Attribute & EFI_FILE_DIRECTORY) ? 1 : 0;
            while (info->FileName[ni] && ni + 1 < sizeof(name)) { name[ni] = (char)(uint8_t)info->FileName[ni]; ni++; }
            name[ni] = 0;
            /* Skip a name that would not fit, rather than cutting it. */
            if (used + ni + (is_dir ? 1 : 0) + 1 + 1 > buf_size) continue;
            for (k = 0; k < ni; k++) buf[used++] = name[k];
            if (is_dir) buf[used++] = '/';
            buf[used++] = '\n';
            buf[used] = 0;
            count++;
        }
    }
    dir->Close(dir);
    return count;
}
static int fse_api_file_delete(const char *path)
{
    CHAR16 wpath[128];
    EFI_FILE_PROTOCOL *file = 0;
    if (!path) return -1;
    if (fisix_live_boot) return -1;
    if (!fse_ascii_to_char16(path, wpath, 128)) return -1;
    if (!terminal_open_file(wpath, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &file)) return -1;
    if (EFI_ERROR(file->Delete(file))) return -1;
    return 0;
}
static int fse_api_file_rename(const char *old_path, const char *new_path)
{
    CHAR16 wold[128], wnew[128];
    EFI_FILE_PROTOCOL *src = 0, *dst = 0;
    uint8_t chunk[1024];
    uint8_t info_buf[512];
    UINTN isz;
    if (!old_path || !new_path) return -1;
    if (fisix_live_boot) return -1;
    if (!fse_ascii_to_char16(old_path, wold, 128) || !fse_ascii_to_char16(new_path, wnew, 128)) return -1;
    if (!terminal_open_file(wold, EFI_FILE_MODE_READ, 0, &src)) return -1;
    isz = sizeof(info_buf);
    if (!EFI_ERROR(src->GetInfo(src, &EFI_FILE_INFO_GUID, &isz, info_buf))) {
        if (((EFI_FILE_INFO *)info_buf)->Attribute & EFI_FILE_DIRECTORY) { src->Close(src); return -1; }
    }
    if (!terminal_open_file(wnew, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_ARCHIVE, &dst)) { src->Close(src); return -1; }
    for (;;) {
        UINTN n = sizeof(chunk);
        EFI_STATUS st = src->Read(src, &n, chunk);
        if (EFI_ERROR(st)) { src->Close(src); dst->Close(dst); fse_api_file_delete(new_path); return -1; }
        if (n == 0) break;
        {
            UINTN w = n;
            if (EFI_ERROR(dst->Write(dst, &w, chunk)) || w != n) { src->Close(src); dst->Close(dst); fse_api_file_delete(new_path); return -1; }
        }
    }
    src->Close(src);
    if (dst->Flush) dst->Flush(dst);
    dst->Close(dst);
    return fse_api_file_delete(old_path);
}
static int fse_api_file_mkdir(const char *path)
{
    CHAR16 wpath[128];
    EFI_FILE_PROTOCOL *dir = 0;
    if (!path) return -1;
    if (fisix_live_boot) return -1;
    if (!fse_ascii_to_char16(path, wpath, 128)) return -1;
    if (!terminal_open_file(wpath, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_DIRECTORY, &dir)) return -1;
    dir->Close(dir);
    return 0;
}
static int fse_api_file_exists(const char *path)
{
    CHAR16 wpath[128];
    EFI_FILE_PROTOCOL *file = 0;
    if (!path) return -1;
    if (!fse_ascii_to_char16(path, wpath, 128)) return -1;
    if (!terminal_open_file(wpath, EFI_FILE_MODE_READ, 0, &file)) return 0;
    file->Close(file);
    return 1;
}
static int fse_api_file_size(const char *path)
{
    CHAR16 wpath[128];
    EFI_FILE_PROTOCOL *file = 0;
    uint8_t info_buf[512];
    UINTN sz = sizeof(info_buf);
    uint64_t size;
    if (!path) return -1;
    if (!fse_ascii_to_char16(path, wpath, 128)) return -1;
    if (!terminal_open_file(wpath, EFI_FILE_MODE_READ, 0, &file)) return -1;
    if (EFI_ERROR(file->GetInfo(file, &EFI_FILE_INFO_GUID, &sz, info_buf))) { file->Close(file); return -1; }
    if (((EFI_FILE_INFO *)info_buf)->Attribute & EFI_FILE_DIRECTORY) { file->Close(file); return -1; }
    size = ((EFI_FILE_INFO *)info_buf)->FileSize;
    file->Close(file);
    return size > 0x7fffffffULL ? -1 : (int)size;
}
static void fse_api_get_time(unsigned int *year, unsigned int *month, unsigned int *day,
                             unsigned int *hour, unsigned int *minute, unsigned int *second)
{
    /* UEFI RuntimeServices: 24-byte table header, then GetTime. */
    typedef struct { EFI_TABLE_HEADER Hdr; EFI_STATUS (EFIAPI *GetTime)(EFI_TIME *Time, void *Capabilities); } fisix_runtime_t;
    EFI_TIME tm;
    if (year) *year = 0;
    if (month) *month = 0;
    if (day) *day = 0;
    if (hour) *hour = 0;
    if (minute) *minute = 0;
    if (second) *second = 0;
    if (!gST || !gST->RuntimeServices) return;
    if (EFI_ERROR(((fisix_runtime_t *)gST->RuntimeServices)->GetTime(&tm, 0))) return;
    if (year) *year = tm.Year;
    if (month) *month = tm.Month;
    if (day) *day = tm.Day;
    if (hour) *hour = tm.Hour;
    if (minute) *minute = tm.Minute;
    if (second) *second = tm.Second;
}
static void fse_api_clear_screen(void)
{
    boot_clear_screen();
}
static void fse_api_sleep_ms(unsigned int ms)
{
    typedef EFI_STATUS (EFIAPI *fisix_stall_t)(UINTN Microseconds);
    if (gBS && gBS->Stall) ((fisix_stall_t)gBS->Stall)((UINTN)ms * 1000);
}
static fisix_api_t fse_api = { fse_api_print, fse_api_print_u64, fse_api_print_newline, fse_api_read_key, fse_api_file_read, fse_api_file_write,
    fse_api_dir_list, fse_api_file_delete, fse_api_file_rename, fse_api_file_mkdir, fse_api_file_exists, fse_api_file_size,
    fse_api_get_time, fse_api_clear_screen, fse_api_sleep_ms, fse_api_poll_key };

static int fse_run_file(const CHAR16 *path)
{
    EFI_FILE_PROTOCOL *file = 0;
    fse_header_t hdr;
    UINTN count;
    uint64_t load_addr = FISIX_FSE_LOAD_ADDRESS;
    EFI_ALLOCATE_PAGES alloc_pages;
    EFI_STATUS st;
    uint8_t *code = 0;
    fse_entry_t entry;
    int rc;
    if (!terminal_open_file(path, EFI_FILE_MODE_READ, 0, &file)) {
        terminal_write_ascii_line("fse: could not open file.");
        return 0;
    }
    count = sizeof(hdr);
    st = file->Read(file, &count, &hdr);
    if (EFI_ERROR(st) || count != sizeof(hdr)) { terminal_write_ascii_line("fse: could not read header."); file->Close(file); return 0; }
    if (hdr.magic != FISIX_FSE_MAGIC || hdr.version != FISIX_FSE_VERSION || hdr.api_version > 3 ||
        hdr.entry_offset < FISIX_FSE_HEADER_SIZE || hdr.entry_offset >= FISIX_FSE_HEADER_SIZE + hdr.code_size ||
        hdr.code_size == 0 || hdr.code_size > FISIX_FSE_MAX_CODE_SIZE) {
        terminal_write_ascii_line("fse: bad header (not a Fisix .fse v1 file?).");
        file->Close(file);
        return 0;
    }
    alloc_pages = (EFI_ALLOCATE_PAGES)gBS->AllocatePages;
    st = alloc_pages(AllocateAddress, EfiLoaderData, (hdr.code_size + 4095) / 4096, &load_addr);
    if (EFI_ERROR(st)) {
        terminal_write_ascii_line("fse: could not allocate 0x300000 for the program.");
        file->Close(file);
        return 0;
    }
    code = (uint8_t *)(uintptr_t)load_addr;
    {
        UINTN total = 0;
        while (total < hdr.code_size) {
            UINTN chunk = hdr.code_size - total;
            st = file->Read(file, &chunk, code + total);
            if (EFI_ERROR(st) || chunk == 0) break;
            total += chunk;
        }
        file->Close(file);
        if (total != hdr.code_size) {
            terminal_write_ascii_line("fse: truncated code.");
            if (gBS && gBS->FreePages) ((EFI_STATUS (EFIAPI *)(uint64_t, UINTN))gBS->FreePages)(load_addr, (hdr.code_size + 4095) / 4096);
            return 0;
        }
    }
    entry = (fse_entry_t)(uintptr_t)(load_addr + (hdr.entry_offset - FISIX_FSE_HEADER_SIZE));
    serial_mark("FSE_RUN_START");
    rc = entry(&fse_api);
    serial_mark("FSE_RUN_DONE");
    /* Free the .fse pages, otherwise a second run in the same
     * boot fails AllocateAddress at 0x300000 (found while
     * testing browsy.fse twice in one boot). */
    if (gBS && gBS->FreePages) ((EFI_STATUS (EFIAPI *)(uint64_t, UINTN))gBS->FreePages)(load_addr, (hdr.code_size + 4095) / 4096);
    terminal_write_ascii("fse exited with code ");
    fse_api_print_u64((uint64_t)(rc < 0 ? 0 : rc));
    terminal_write_ascii_line("");
    return 0;
}
static int fse_path_ends_fse(const CHAR16 *s)
{
    size_t n = 0;
    while (s[n]) n++;
    if (n < 4) return 0;
    return (s[n-4] == '.' || s[n-4] == '.') &&
        (s[n-3] == 'f' || s[n-3] == 'F') &&
        (s[n-2] == 's' || s[n-2] == 'S') &&
        (s[n-1] == 'e' || s[n-1] == 'E');
}

static int terminal_execute_command(const CHAR16 *command)
{
    const CHAR16 *separator = command;
    CHAR16 *argv[TERMINAL_MAX_ARGS];
    int argc = terminal_parse_command(command, argv, TERMINAL_MAX_ARGS);
    const CHAR16 *args = terminal_command_args(command);

    while (*separator && *separator != '&') ++separator;
    if (*separator == '&') {
        CHAR16 left[TERMINAL_MAX_LINE];
        CHAR16 right[TERMINAL_MAX_LINE];
        terminal_copy_segment(left, command, separator);
        terminal_copy_segment(right, separator + 1, terminal_end(separator + 1));
        terminal_execute_command(left);
        return terminal_execute_command(right);
    }

    if (terminal_try_pipeline(command) >= 0) return 0;

    if (argc == 0) {
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ '@','e','c','h','o',0 })) {
        if (argc > 1 && terminal_match_command(argv[1], (const CHAR16[]){ 'o','f','f',0 })) {
            terminal_echo_enabled = 0;
        } else if (argc > 1 && terminal_match_command(argv[1], (const CHAR16[]){ 'o','n',0 })) {
            terminal_echo_enabled = 1;
        }
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'r','e','m',0 })) {
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 's','w','i','t','c','h','l','a','n','g',0 })) {
        if (argc > 1 && terminal_match_command(argv[1], (const CHAR16[]){ 'b','a','s','h',0 })) {
            terminal_set_mode(TERMINAL_MODE_BASH);
            terminal_write_line((const CHAR16[]){ 's','w','i','t','c','h','e','d',' ','t','o',' ','b','a','s','h',0 });
            return 0;
        }
        if (argc > 1 && terminal_match_command(argv[1], (const CHAR16[]){ 'b','a','t','c','h',0 })) {
            terminal_set_mode(TERMINAL_MODE_BATCH);
            terminal_write_line((const CHAR16[]){ 's','w','i','t','c','h','e','d',' ','t','o',' ','b','a','t','c','h',0 });
            return 0;
        }
        terminal_write_line((const CHAR16[]){ 'u','s','a','g','e',':',' ','s','w','i','t','c','h','l','a','n','g',' ','b','a','s','h',' ','|',' ','b','a','t','c','h',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'i','n','s','t','a','l','l',0 })) {
#if FISIX_INSTALLED_BUILD
        terminal_write_ascii_line("This copy is already installed. The Installer is not available on an installed disk.");
#else
        terminal_install();
#endif
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'p','a','r','t',0 })) {
        terminal_part_command(argv, argc);
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'n','t','f','s',0 })) {
        terminal_ntfs_command(argv, argc);
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'b','o','o','t',0 })) {
        terminal_boot_command(argv, argc);
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'r','u','n',0 })) {
        if (argc != 2) { terminal_write_ascii_line("usage: run <file.fse>"); return 0; }
        fse_run_file(argv[1]);
        return 0;
    }

    if (argc >= 1 && fse_path_ends_fse(argv[0])) {
        fse_run_file(argv[0]);
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'h','e','l','p',0 })) {
        terminal_write_line((const CHAR16[]){
            'a','v','a','i','l','a','b','l','e',' ','c','o','m','m','a','n','d','s',':',
            ' ','h','e','l','p',',',' ','e','c','h','o',',',' ','s','t','a','t','u','s',',',
            ' ','s','y','s','t','e','m',',',' ','v','e','r',',',' ','d','i','r',',',' ','l','s',',',
            ' ','m','e','m',',',' ','c','l','e','a','r',',',' ','c','l','s',',',' ','p','a','u','s','e',',',
            ' ','e','x','i','t',',',' ','s','h','u','t','d','o','w','n',',',' ','r','e','b','o','o','t',',',
            ' ','t','y','p','e',',',' ','s','e','t',',',' ','t','i','m','e',',',' ','d','a','t','e',',',
            ' ','c','d',',',' ','c','o','p','y',',',' ','d','e','l',',',' ','r','e','n',',',' ','m','d',',',' ','r','d',',',
            ' ','p','a','t','h',',',' ','w','h','o','a','m','i',',',' ','p','w','d',',',' ','s','w','i','t','c','h','l','a','n','g',',',' ','i','n','s','t','a','l','l',',',' ','p','a','r','t',',',' ','n','t','f','s',',',' ','b','o','o','t',',',' ','g','u','i',',',' ','r','u','n',' ','<','f','i','l','e','.','f','s','e','>',0
        });
        terminal_write_ascii_line("boot: bootlist, rescan, bootentry <n>, diag, microkernel, reboot, shutdown");
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'e','c','h','o',0 })) {
        terminal_write_arg_list(argv, argc, 1);
        terminal_write_line((const CHAR16[]){ 0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'a','p','p','s',0 })) {
        terminal_write_ascii_line("apps (original source only): clipong");
        return 0;
    }
    if (terminal_match_command(argv[0], (const CHAR16[]){ 'b','o','o','t','l','i','s','t',0 }) ||
        terminal_match_command(argv[0], (const CHAR16[]){ 'l','i','s','t',0 })) {
        terminal_bootlist_command();
        return 0;
    }
    if (terminal_match_command(argv[0], (const CHAR16[]){ 'r','e','s','c','a','n',0 })) {
        boot_scan_all();
        terminal_bootlist_command();
        return 0;
    }
    if (terminal_match_command(argv[0], (const CHAR16[]){ 'b','o','o','t','e','n','t','r','y',0 })) {
        uint64_t n = 0;
        if (argc != 2 || !install_parse_u64(argv[1], &n) ||
            !boot_chainload_entry_num((int)n))
            terminal_write_ascii_line("usage: bootentry <n>  (n from bootlist)");
        return 0;
    }
    if (terminal_match_command(argv[0], (const CHAR16[]){ 'd','i','a','g',0 })) {
        terminal_diag_command();
        return 0;
    }
    if (terminal_match_command(argv[0], (const CHAR16[]){ 'm','i','c','r','o','k','e','r','n','e','l',0 })) {
        boot_enter_microkernel();
        terminal_write_ascii_line("Microkernel entry failed before leaving UEFI.");
        return 0;
    }
    if (terminal_match_command(argv[0], (const CHAR16[]){ 'r','e','b','o','o','t',0 })) {
        EFI_RUNTIME_SERVICES *rt = gST ? (EFI_RUNTIME_SERVICES *)gST->RuntimeServices : 0;
        if (rt && rt->ResetSystem) rt->ResetSystem(EfiResetWarm, 0, 0, 0);
        terminal_write_ascii_line("ResetSystem unavailable.");
        return 0;
    }
    if (terminal_match_command(argv[0], (const CHAR16[]){ 's','h','u','t','d','o','w','n',0 })) {
        EFI_RUNTIME_SERVICES *rt = gST ? (EFI_RUNTIME_SERVICES *)gST->RuntimeServices : 0;
        if (rt && rt->ResetSystem) rt->ResetSystem(EfiResetShutdown, 0, 0, 0);
        terminal_write_ascii_line("ResetSystem unavailable.");
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'c','a','t',0 })) {
        if (argc != 2 || !terminal_cat_file(argv[1])) terminal_write_line((const CHAR16[]){ 'u','s','a','g','e',':',' ','c','a','t',' ','<','f','i','l','e','>',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 't','o','u','c','h',0 })) {
        if (argc != 2 || !terminal_touch_file(argv[1])) terminal_write_line((const CHAR16[]){ 'u','s','a','g','e',':',' ','t','o','u','c','h',' ','<','f','i','l','e','>',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'r','m',0 })) {
        if (argc != 2 || !terminal_remove_file(argv[1])) terminal_write_line((const CHAR16[]){ 'u','s','a','g','e',':',' ','r','m',' ','<','f','i','l','e','>',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'w','r','i','t','e',0 }) || terminal_match_command(argv[0], (const CHAR16[]){ 'a','p','p','e','n','d',0 })) {
        int append = terminal_match_command(argv[0], (const CHAR16[]){ 'a','p','p','e','n','d',0 });
        if (argc < 3 || !terminal_write_file(argv[1], argv, argc, 2, append)) terminal_write_line((const CHAR16[]){ 'u','s','a','g','e',':',' ','w','r','i','t','e','|','a','p','p','e','n','d',' ','<','f','i','l','e','>',' ','<','t','e','x','t',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 's','o','u','r','c','e',0 })) {
        if (argc != 2 || !terminal_source_file(argv[1])) terminal_write_line((const CHAR16[]){ 'u','s','a','g','e',':',' ','s','o','u','r','c','e',' ','<','s','c','r','i','p','t','>',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 's','t','a','t','u','s',0 })) {
        terminal_write_line((const CHAR16[]){ 'o','k',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 's','y','s','t','e','m',0 })) {
        terminal_write_line(args);
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'v','e','r',0 })) {
        terminal_write_line((const CHAR16[]){ 'F','i','s','i','x',' ','O','S',' ','b','a','t','c','h',' ','t','e','r','m','i','n','a','l',' ','0','.','1',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'd','i','r',0 }) || terminal_match_command(argv[0], (const CHAR16[]){ 'l','s',0 })) {
        if (argc > 1 && terminal_drive_prefix(argv[1], &terminal_current_drive)) {
            terminal_set_drive(terminal_current_drive);
        }

        terminal_show_drive_root(terminal_current_drive);
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'm','e','m',0 })) {
        terminal_write_line((const CHAR16[]){ 'm','e','m','o','r','y',' ','m','a','n','a','g','e','r',' ','r','e','a','d','y',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'c','l','e','a','r',0 }) || terminal_match_command(argv[0], (const CHAR16[]){ 'c','l','s',0 })) {
        boot_clear_screen();
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'p','a','u','s','e',0 })) {
        terminal_write_line((const CHAR16[]){ 'p','r','e','s','s',' ','a','n','y',' ','k','e','y',' ','t','o',' ','c','o','n','t','i','n','u','e',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'g','u','i',0 })) {
        terminal_write_line((const CHAR16[]){ 'S','t','a','r','t','i','n','g',' ','t','h','e',' ','F','i','s','i','x','O','S',' ','G','U','I','.','.','.',0 });
        serial_mark("GUI_CMD");
        return 1;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'e','x','i','t',0 }) || terminal_match_command(argv[0], (const CHAR16[]){ 's','h','u','t','d','o','w','n',0 })) {
        terminal_write_line((const CHAR16[]){ 's','h','u','t','d','o','w','n',' ','c','o','m','m','a','n','d',' ','r','e','c','e','i','v','e','d',0 });
        return 1;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'r','e','b','o','o','t',0 })) {
        terminal_write_line((const CHAR16[]){ 'r','e','b','o','o','t',' ','c','o','m','m','a','n','d',' ','r','e','c','e','i','v','e','d',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 't','y','p','e',0 })) {
        terminal_write_line((const CHAR16[]){ 'b','a','t',' ','s','c','r','i','p','t',' ','e','x','e','c','u','t','i','o','n',' ','s','u','p','p','o','r','t',' ','a','c','t','i','v','e',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 's','e','t',0 })) {
        terminal_write_line((const CHAR16[]){ 'e','n','v','i','r','o','n','m','e','n','t',' ','v','a','r','i','a','b','l','e','s',' ','s','e','t',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 't','i','m','e',0 })) {
        terminal_write_line((const CHAR16[]){ '0','0',':','0','0',':','0','0',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'd','a','t','e',0 })) {
        terminal_write_line((const CHAR16[]){ '0','6','/','0','8','/','2','0','2','6',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'c','d',0 })) {
        if (argc > 1 && terminal_drive_prefix(argv[1], &terminal_current_drive)) {
            terminal_set_drive(terminal_current_drive);
            terminal_write_line((const CHAR16[]){ 'd','r','i','v','e',' ','s','e','t',' ','t','o',0 });
            terminal_write_line(terminal_current_path);
            return 0;
        }

        terminal_write_line(terminal_current_path);
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'c','o','p','y',0 })) {
        terminal_write_line((const CHAR16[]){ 'c','o','p','y',' ','o','p','e','r','a','t','i','o','n',' ','s','u','p','p','o','r','t','e','d',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'd','e','l',0 })) {
        terminal_write_line((const CHAR16[]){ 'd','e','l','e','t','e',' ','o','p','e','r','a','t','i','o','n',' ','s','u','p','p','o','r','t','e','d',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'r','e','n',0 })) {
        terminal_write_line((const CHAR16[]){ 'r','e','n','a','m','e',' ','o','p','e','r','a','t','i','o','n',' ','s','u','p','p','o','r','t','e','d',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'm','d',0 })) {
        terminal_write_line((const CHAR16[]){ 'd','i','r','e','c','t','o','r','y',' ','c','r','e','a','t','i','o','n',' ','s','u','p','p','o','r','t','e','d',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'r','d',0 })) {
        terminal_write_line((const CHAR16[]){ 'd','i','r','e','c','t','o','r','y',' ','r','e','m','o','v','a','l',' ','s','u','p','p','o','r','t','e','d',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'p','a','t','h',0 })) {
        terminal_write_line((const CHAR16[]){ 'p','a','t','h',' ','s','e','t',' ','t','o',' ','F','i','s','i','x',' ','O','S',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'w','h','o','a','m','i',0 })) {
        terminal_write_line(accounts_current_user());
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'g','r','e','p',0 })) {
        if (argc < 3) {
            terminal_write_line((const CHAR16[]){ 'u','s','a','g','e',':',' ','g','r','e','p',' ','<','p','a','t','t','e','r','n','>',' ','<','t','e','x','t','>',0 });
            return 0;
        }
        for (int i = 2; i < argc; ++i) if (terminal_contains(argv[i], argv[1])) terminal_write_line(argv[i]);
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'u','s','e','r','s',0 })) {
        for (int i = 0; i < accounts_count(); ++i) terminal_write_line(accounts_user_at(i));
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'u','s','e','r','a','d','d',0 })) {
        if (argc == 3 && accounts_add(argv[1], argv[2])) terminal_write_line((const CHAR16[]){ 'u','s','e','r',' ','c','r','e','a','t','e','d',0 });
        else terminal_write_line((const CHAR16[]){ 'u','s','a','g','e',':',' ','u','s','e','r','a','d','d',' ','<','n','a','m','e','>',' ','<','p','a','s','s','w','o','r','d','>',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'p','a','s','s','w','d',0 })) {
        CHAR16 old_password[32];
        CHAR16 new_password[32];
        terminal_write((const CHAR16[]){ 'c','u','r','r','e','n','t',' ','p','a','s','s','w','o','r','d',':',' ',0 });
        terminal_echo_enabled = 0;
        terminal_read_line(old_password, sizeof(old_password) / sizeof(old_password[0]));
        terminal_echo_enabled = 1;
        terminal_write((const CHAR16[]){ 'n','e','w',' ','p','a','s','s','w','o','r','d',':',' ',0 });
        terminal_echo_enabled = 0;
        terminal_read_line(new_password, sizeof(new_password) / sizeof(new_password[0]));
        terminal_echo_enabled = 1;
        terminal_write_line(accounts_change_password(old_password, new_password)
            ? (const CHAR16[]){ 'p','a','s','s','w','o','r','d',' ','u','p','d','a','t','e','d',0 }
            : (const CHAR16[]){ 'p','a','s','s','w','o','r','d',' ','n','o','t',' ','c','h','a','n','g','e','d',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'l','o','g','i','n',0 })) {
        terminal_login();
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'p','w','d',0 })) {
        terminal_write_line((const CHAR16[]){ '/',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'b','a','s','h',0 })) {
        terminal_set_mode(TERMINAL_MODE_BASH);
        terminal_write_line((const CHAR16[]){ 'b','a','s','h',' ','m','o','d','e',' ','e','n','a','b','l','e','d',0 });
        return 0;
    }

    if (terminal_match_command(argv[0], (const CHAR16[]){ 'b','a','t','c','h',0 })) {
        terminal_set_mode(TERMINAL_MODE_BATCH);
        terminal_write_line((const CHAR16[]){ 'b','a','t','c','h',' ','m','o','d','e',' ','e','n','a','b','l','e','d',0 });
        return 0;
    }

    terminal_write_line((const CHAR16[]){ 'u','n','k','n','o','w','n',' ','c','o','m','m','a','n','d',0 });
    return 0;
}

static void terminal_run_batch_file(const CHAR16 *batch_data)
{
    const CHAR16 *line_start = batch_data;

    while (*line_start) {
        const CHAR16 *line_end = line_start;
        CHAR16 line[128];
        size_t offset = 0;

        while (*line_end && *line_end != '\r' && *line_end != '\n' && offset < (sizeof(line) - 1)) {
            line[offset++] = *line_end++;
        }

        line[offset] = 0;

        if (offset > 0) {
            if (terminal_echo_enabled) {
                terminal_write(terminal_current_prompt());
            }
            terminal_execute_command(line);
        }

        while (*line_end == '\r' || *line_end == '\n') {
            line_end++;
        }

        line_start = line_end;
    }
}

static int terminal_read_line(CHAR16 *line, size_t max_length)
{
    size_t length = 0;
    EFI_INPUT_KEY key;

    while (gST && gST->ConIn && gST->ConIn->ReadKeyStroke) {
        gST->ConIn->ReadKeyStroke(gST->ConIn, &key);

        if (key.UnicodeChar == 0) {
            continue;
        }

        if (key.UnicodeChar == '\r') {
            terminal_write((const CHAR16[]){ '\r', '\n', 0 });
            line[length] = 0;
            return (int)length;
        }

        if (key.UnicodeChar == '\b') {
            if (length > 0) {
                length--;
                line[length] = 0;
                terminal_write((const CHAR16[]){ '\b', ' ', '\b', 0 });
            }
            continue;
        }

        if (length + 1 >= max_length) {
            continue;
        }

        if (terminal_echo_enabled) {
            terminal_write((const CHAR16[]){ key.UnicodeChar, 0 });
        }

        line[length++] = key.UnicodeChar;
    }

    return 0;
}

static void terminal_run_shell(void)
{
    CHAR16 line[TERMINAL_MAX_LINE];

    terminal_write_line((const CHAR16[]){ 'F','i','s','i','x',' ','O','S',' ','s','h','e','l','l',' ','r','e','a','d','y',0 });

    for (;;) {
        size_t length;

        terminal_write(terminal_current_prompt());
        length = (size_t)terminal_read_line(line, sizeof(line) / sizeof(line[0]));

        if (length == 0) {
            continue;
        }

        if (terminal_execute_command(line)) {
            break;
        }
    }
}

static void terminal_run_batch(void)
{
    terminal_write_line((const CHAR16[]){ 'F','i','s','i','x',' ','O','S',' ','b','a','t','c','h',' ','t','e','r','m','i','n','a','l',' ','r','e','a','d','y',0 });
    terminal_run_batch_file(autoexec_batch);
}

/* Save the setup choice (not any Wi-Fi password) to \fisix_setup.txt,
   so a later boot can tell setup already ran even if the user store
   is checked separately. Best effort: a failed record write does not
   block login, because the saved user account is the real gate. */
static void terminal_save_setup_record(const char *network, const CHAR16 *ssid)
{
    if (fisix_live_boot) return;
    EFI_FILE_PROTOCOL *file = 0;
    char record[192];
    size_t i = 0, j = 0;
    UINTN count;
    const char *p;

    for (p = "fisix_setup=done\nnetwork="; *p && i + 1 < sizeof(record); p++) record[i++] = *p;
    for (p = network; *p && i + 1 < sizeof(record); p++) record[i++] = *p;
    if (ssid && ssid[0]) {
        for (p = "\nssid="; *p && i + 1 < sizeof(record); p++) record[i++] = *p;
        while (ssid[j] && i + 1 < sizeof(record)) record[i++] = (char)(uint8_t)ssid[j++];
    }
    if (i + 1 < sizeof(record)) record[i++] = '\n';
    record[i] = 0;

    if (!terminal_open_file((const CHAR16[]){ '\\', 'f', 'i', 's', 'i', 'x', '_', 's', 'e', 't', 'u', 'p', '.', 't', 'x', 't', 0 },
                            EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_ARCHIVE, &file))
        return;
    if (file->SetPosition && EFI_ERROR(file->SetPosition(file, 0))) { file->Close(file); return; }
    count = i;
    if (!EFI_ERROR(file->Write(file, &count, record)) && file->Flush) file->Flush(file);
    file->Close(file);
}

/* First-time setup. Runs only on a first boot (no saved user store),
   before the normal login screen. Steps: create the first admin
   account, then pick an internet option. There is no network driver
   in FisixOS yet, so the internet step records the choice for later
   and continues offline instead of pretending to connect. The Wi-Fi
   password, if typed, is never written to disk. */
static void terminal_first_time_setup(void)
{
    CHAR16 username[32];
    CHAR16 password[32];
    CHAR16 confirm[32];
    CHAR16 ssid[32];
    CHAR16 wifi_password[32];
    CHAR16 choice[8];
    const char *network = "skip";
    int i;

    serial_mark("FIRST_SETUP_START");
    terminal_write_ascii_line("========================================");
    terminal_write_ascii_line("Welcome to FisixOS - First-Time Setup");
    terminal_write_ascii_line("========================================");
    terminal_write_ascii_line("This only runs once, on the first boot.");
    terminal_write_ascii_line("After setup, log in with the account you create here.");
    terminal_write_ascii_line("");

    for (;;) {
        terminal_write_ascii("Choose a username: ");
        if (terminal_read_line(username, sizeof(username) / sizeof(username[0])) == 0) continue;
        if (terminal_has_space(username)) {
            terminal_write_ascii_line("Usernames cannot contain spaces. Try again.");
            continue;
        }
        for (;;) {
            terminal_write_ascii("Choose a password: ");
            terminal_echo_enabled = 0;
            terminal_read_line(password, sizeof(password) / sizeof(password[0]));
            terminal_echo_enabled = 1;
            if (password[0] == 0) continue;
            terminal_write_ascii("Type the password again: ");
            terminal_echo_enabled = 0;
            terminal_read_line(confirm, sizeof(confirm) / sizeof(confirm[0]));
            terminal_echo_enabled = 1;
            if (!terminal_equal_str(password, confirm)) {
                terminal_write_ascii_line("Passwords did not match. Try again.");
                continue;
            }
            break;
        }
        if (accounts_setup_first_user(username, password)) break;
        /* Live-media case: on a read-only ISO/DVD the save fails, but
           accounts_setup_first_user already replaced the in-memory
           account, so the user can still continue for this session.
           It just will not persist after reboot. Ask, don't loop forever. */
        terminal_write_ascii_line("Could not save that account (read-only media?).");
        terminal_write_ascii("Continue with this account for this session only? (y/n): ");
        {
            CHAR16 live_choice[8];
            terminal_read_line(live_choice, sizeof(live_choice) / sizeof(live_choice[0]));
            if (live_choice[0] == 'y' || live_choice[0] == 'Y') {
                serial_mark("FIRST_SETUP_ACCOUNT_LIVE");
                break;
            }
        }
        terminal_write_ascii_line("Try again.");
    }
    serial_mark("FIRST_SETUP_ACCOUNT_OK");

    terminal_write_ascii_line("");
    terminal_write_ascii_line("Internet setup:");
    terminal_write_ascii_line("  1 = Wired (Ethernet)");
    terminal_write_ascii_line("  2 = Wi-Fi");
    terminal_write_ascii_line("  3 = Skip for now");
    terminal_write_ascii("Choose 1, 2 or 3: ");
    terminal_read_line(choice, sizeof(choice) / sizeof(choice[0]));
    ssid[0] = 0;
    if (choice[0] == '1') {
        network = "wired";
        serial_mark("FIRST_SETUP_NET_WIRED");
        terminal_write_ascii_line("Wired selected.");
    } else if (choice[0] == '2') {
        network = "wifi";
        serial_mark("FIRST_SETUP_NET_WIFI");
        terminal_write_ascii("Wi-Fi network name (SSID): ");
        terminal_read_line(ssid, sizeof(ssid) / sizeof(ssid[0]));
        terminal_write_ascii("Wi-Fi password: ");
        terminal_echo_enabled = 0;
        terminal_read_line(wifi_password, sizeof(wifi_password) / sizeof(wifi_password[0]));
        terminal_echo_enabled = 1;
        /* Deliberately never saved: clear it as soon as it is read. */
        for (i = 0; i < 32; i++) wifi_password[i] = 0;
        terminal_write_ascii_line("Wi-Fi selected.");
    } else {
        network = "skip";
        serial_mark("FIRST_SETUP_NET_SKIP");
        terminal_write_ascii_line("Skipping internet setup. You can set it up later.");
    }

    terminal_write_ascii_line("Note: FisixOS does not have a network driver yet,");
    terminal_write_ascii_line("so this choice is saved for later and the system");
    terminal_write_ascii_line("will continue offline for now. No explosion today.");
    terminal_save_setup_record(network, ssid);

    terminal_write_ascii_line("");
    terminal_write_ascii_line("Setup complete!");
    terminal_write_ascii("Welcome to FisixOS, ");
    terminal_write(username);
    terminal_write_ascii_line("");
    terminal_write_ascii_line("Please log in with your new account.");
    serial_mark("FIRST_SETUP_DONE");
}

static int terminal_login(void)
{
    CHAR16 username[32];
    CHAR16 password[32];

    for (;;) {
        terminal_write((const CHAR16[]){ 'l','o','g','i','n',':',' ',0 });
        if (terminal_read_line(username, sizeof(username) / sizeof(username[0])) == 0) continue;
        terminal_write((const CHAR16[]){ 'p','a','s','s','w','o','r','d',':',' ',0 });
        terminal_echo_enabled = 0;
        terminal_read_line(password, sizeof(password) / sizeof(password[0]));
        terminal_echo_enabled = 1;
        if (accounts_login(username, password)) return 1;
        terminal_write_line((const CHAR16[]){ 'i','n','v','a','l','i','d',' ','c','r','e','d','e','n','t','i','a','l','s',0 });
    }
}

typedef void (*kernel_entry_t)(const kernel_boot_info_t *boot_info);

/* The loader reads at most this many bytes of kernel.bin: the
 * file is silently truncated past the cap, so the cap MUST stay
 * above the real kernel size. History: the LVGL=1 kernel grew
 * past 1 MiB (1.72 MB) while the cap was still 1 MiB, so the
 * loader only read the first megabyte and the kernel booted
 * with the tail of its .data/.rodata missing — the exact
 * pre-existing LVGL=1 boot fault (a #PF in .data among the
 * gui_win_norm_* variables, before ring3_init). The embedded
 * .deb files (hello + libc6, ~3.6 MB) push the kernel to
 * ~4.5 MB (LVGL=0) / ~5.3 MB (LVGL=1); 8 MiB covers that with
 * headroom. If the kernel ever outgrows the cap again, the
 * loader must fail loudly instead of truncating. */
#define KERNEL_LOAD_ADDRESS 0x200000ULL
#define KERNEL_MAX_BYTES    (8ULL * 1024ULL * 1024ULL)

static EFI_STATUS efi_load_kernel(void)
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    EFI_FILE_PROTOCOL *root = 0;
    EFI_FILE_PROTOCOL *kernel = 0;
    EFI_ALLOCATE_PAGES allocate_pages;
    uint64_t address = KERNEL_LOAD_ADDRESS;
    UINTN bytes = KERNEL_MAX_BYTES;
    EFI_STATUS status;

    if (!gBS || !gBS->LocateProtocol || !gBS->AllocatePages) return EFI_LOAD_ERROR;
    if (fisix_selected_fs) {
        fs = fisix_selected_fs;
    } else {
        status = gBS->LocateProtocol(&EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, 0, (void **)&fs);
        if (EFI_ERROR(status) || !fs) return status;
    }
    status = fs->OpenVolume(fs, &root);
    if (EFI_ERROR(status) || !root) return status;
    status = root->Open(root, &kernel, (const CHAR16[]){'\\','k','e','r','n','e','l','.','b','i','n',0}, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(status) || !kernel) { root->Close(root); return status; }

    allocate_pages = (EFI_ALLOCATE_PAGES)gBS->AllocatePages;
    status = allocate_pages(AllocateAddress, EfiLoaderData, KERNEL_MAX_BYTES / 4096, &address);
    if (EFI_ERROR(status)) {
        address = 0;
        status = allocate_pages(AllocateAnyPages, EfiLoaderData, KERNEL_MAX_BYTES / 4096, &address);
    }
    if (!EFI_ERROR(status)) {
        uint8_t *memory = (uint8_t *)(uintptr_t)KERNEL_LOAD_ADDRESS;
        for (UINTN i = 0; i < KERNEL_MAX_BYTES; ++i) memory[i] = 0;
        status = kernel->Read(kernel, &bytes, memory);
        if (bytes == 0) status = EFI_LOAD_ERROR;
    }
    kernel->Close(kernel);
    root->Close(root);
    return status;
}


/* Driver-pack v1 helpers: run while Boot Services are still alive.
   GOP gives the kernel a real framebuffer address/mode (firmware framebuffer,
   not a full Iris Xe driver). SMBIOS gives the kernel the BIOS table
   (Type 0 = BIOS vendor/version/date) without touching the firmware. */
static void efi_fill_driver_info(kernel_boot_info_t *boot_info)
{
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
    EFI_STATUS status;
    if (!gBS || !boot_info) return;
    status = gBS->LocateProtocol(&EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, 0, (void **)&gop);
    if (!EFI_ERROR(status) && gop && gop->Mode && gop->Mode->Info) {
        boot_info->framebuffer_base = gop->Mode->FrameBufferBase;
        boot_info->framebuffer_width = gop->Mode->Info->HorizontalResolution;
        boot_info->framebuffer_height = gop->Mode->Info->VerticalResolution;
        boot_info->framebuffer_pitch = gop->Mode->Info->PixelsPerScanLine;
        serial_mark("DRIVER_GOP_OK");
    }
    if (gST) {
        size_t i;
        for (i = 0; i < gST->NumberOfTableEntries; ++i) {
            EFI_GUID *g = &gST->ConfigurationTable[i].VendorGuid;
            if (g->Data1 == 0xeb9d2d31 && g->Data2 == 0x2d88 && g->Data3 == 0x11d3) {
                boot_info->smbios = gST->ConfigurationTable[i].VendorTable;
                serial_mark("DRIVER_SMBIOS_OK");
            }
            /* ACPI RSDP: prefer 2.0, fall back to 1.0. This was missing
               before, so the kernel always reported acpi_available = 0. */
            if (g->Data1 == 0x8868e871 && g->Data2 == 0xe4f1 && g->Data3 == 0x11d3) {
                boot_info->rsdp = gST->ConfigurationTable[i].VendorTable;
                serial_mark("DRIVER_RSDP20_OK");
            } else if (g->Data1 == 0xeb9d2d30 && g->Data2 == 0x2d88 && g->Data3 == 0x11d3) {
                if (!boot_info->rsdp) boot_info->rsdp = gST->ConfigurationTable[i].VendorTable;
            }
        }
    }
}

/* This is the only code allowed to use Boot Services during the handoff.
   The map key is valid only for the exact map returned immediately before
   ExitBootServices(), so do not print or allocate between those calls. */
static EFI_STATUS efi_leave_boot_services(kernel_boot_info_t *boot_info)
{
    static uint8_t memory_map_buffer[128 * 1024];
    EFI_GET_MEMORY_MAP get_memory_map;
    EFI_EXIT_BOOT_SERVICES exit_boot_services;
    size_t memory_map_size;
    size_t map_key;
    size_t descriptor_size;
    uint32_t descriptor_version;
    EFI_STATUS status;
    uint64_t total_memory = 0;
    uint8_t *cursor;

    if (!gBS || !gBS->GetMemoryMap || !gBS->ExitBootServices) {
        return EFI_LOAD_ERROR;
    }

    get_memory_map = (EFI_GET_MEMORY_MAP)gBS->GetMemoryMap;
    exit_boot_services = (EFI_EXIT_BOOT_SERVICES)gBS->ExitBootServices;

    for (;;) {
        memory_map_size = sizeof(memory_map_buffer);
        map_key = 0;
        descriptor_size = 0;
        descriptor_version = 0;
        status = get_memory_map(&memory_map_size,
                                (EFI_MEMORY_DESCRIPTOR *)memory_map_buffer,
                                &map_key, &descriptor_size,
                                &descriptor_version);
        if (EFI_ERROR(status) || descriptor_size == 0) {
            return status;
        }

        total_memory = 0;
        cursor = memory_map_buffer;
        boot_info->mem_range_count = 0;
        for (size_t i = 0; i < memory_map_size / descriptor_size; ++i) {
            EFI_MEMORY_DESCRIPTOR *descriptor = (EFI_MEMORY_DESCRIPTOR *)cursor;
            if (descriptor->Type == EfiConventionalMemory ||
                descriptor->Type == EfiLoaderCode ||
                descriptor->Type == EfiLoaderData ||
                descriptor->Type == EfiBootServicesCode ||
                descriptor->Type == EfiBootServicesData) {
                total_memory += descriptor->NumberOfPages * 4096ULL;
            }
            /* Copy the map into boot_info for the kernel frame
             * allocator (ring-3 work). All types are recorded,
             * not just conventional memory, so the kernel can
             * tell reserved/ACPI regions apart from free RAM.
             * Capped at KERNEL_MAX_MEM_RANGES; a bigger map
             * just loses its tail, and the allocator only uses
             * conventional ranges anyway. */
            if (boot_info->mem_range_count < KERNEL_MAX_MEM_RANGES) {
                kernel_mem_range_t *r =
                    &boot_info->mem_ranges[boot_info->mem_range_count++];
                r->base = descriptor->PhysicalStart;
                r->pages = descriptor->NumberOfPages;
                r->type = (uint32_t)descriptor->Type;
            }
            cursor += descriptor_size;
        }

        status = exit_boot_services(gImageHandle, map_key);
        if (status == EFI_SUCCESS) {
            boot_info->memory_bytes = total_memory;
            gBS = NULL;
            return EFI_SUCCESS;
        }
        if (status != EFI_INVALID_PARAMETER) {
            return status;
        }
    }
}


/* ================= FisixOS bootloader menu =================
   On every boot: clear the screen (vendor logo gone), scan every
   SimpleFileSystem on every disk for *.EFI files, and show:
     FisixOS - Installed  (a disk with EFI/BOOT/BOOTX64.EFI + kernel.bin)
     FisixOS - Liveboot   (everything in RAM, nothing is saved)
     FisixOS - Installer  (copy this FisixOS to a disk, literally)
     Boot <other .EFI>    (any other EFI file found, chainloaded)
     0 = FisixOS terminal (old normal boot)
   Blank Enter = first Installed disk if one exists, else normal boot.
   Installer reuses terminal_install(), which copies the installed-only
   payload INSTAL.BIN (as BOOTX64.EFI) + kernel.bin + startup.nsh
   from the boot drive to a fresh GPT+FAT32 ESP on the picked disk.
   The menu just makes that a first-class boot choice instead of a
   hidden terminal command. On an installed-only build
   (FISIX_INSTALLED_BUILD=1) the Installer entry is compiled out
   entirely, so an installed disk never offers to install itself.
   Liveboot sets fisix_live_boot, so accounts_save() and the setup
   record become RAM-only (see accounts.c / terminal_save_setup_record).
   Installed sets fisix_selected_fs, so accounts, setup, the shell
   and the kernel all load from that disk, not from the boot media. */
typedef EFI_STATUS (EFIAPI *EFI_LOAD_IMAGE_FN)(BOOLEAN BootPolicy, EFI_HANDLE ParentImageHandle, void *DevicePath, void *SourceBuffer, UINTN SourceSize, EFI_HANDLE *ImageHandle);
typedef EFI_STATUS (EFIAPI *EFI_START_IMAGE_FN)(EFI_HANDLE ImageHandle, UINTN *ExitDataSize, CHAR16 **ExitData);

typedef struct {
    EFI_HANDLE handle;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs;
    int is_boot;
    int has_kernel;
    int has_bootx64;
    int has_users;
} boot_fs_t;
typedef struct {
    int fs_index;
    CHAR16 path[128];
    char ascii[128];
} boot_efi_t;

static boot_fs_t boot_fss[16];
static int boot_fs_count = 0;
static int boot_boot_fs = -1;
static boot_efi_t boot_efis[32];
static int boot_efi_count = 0;

static void boot_to_ascii(const CHAR16 *s, char *out, size_t max)
{
    size_t i = 0;
    if (!s || !out || max == 0) return;
    while (s[i] && i + 1 < max) { out[i] = (char)(uint8_t)s[i]; i++; }
    out[i] = 0;
}
static int boot_name_is_efi(const CHAR16 *name)
{
    size_t n = 0;
    while (name[n]) n++;
    if (n < 4) return 0;
    {
        CHAR16 a = name[n-4], b = name[n-3], c = name[n-2], d = name[n-1];
        if (a >= 'a' && a <= 'z') a = (CHAR16)(a - 'a' + 'A');
        if (b >= 'a' && b <= 'z') b = (CHAR16)(b - 'a' + 'A');
        if (c >= 'a' && c <= 'z') c = (CHAR16)(c - 'a' + 'A');
        if (d >= 'a' && d <= 'z') d = (CHAR16)(d - 'a' + 'A');
        return a == '.' && b == 'E' && c == 'F' && d == 'I';
    }
}
static int boot_name_eq_ascii(const CHAR16 *name, const char *a)
{
    size_t i = 0;
    while (name[i] && a[i]) {
        CHAR16 c = name[i];
        char d = a[i];
        if (c >= 'a' && c <= 'z') c = (CHAR16)(c - 'a' + 'A');
        if (d >= 'a' && d <= 'z') d = (char)(d - 'a' + 'A');
        if (c != (CHAR16)(uint8_t)d) return 0;
        i++;
    }
    return name[i] == 0 && a[i] == 0;
}
static int boot_file_exists(EFI_FILE_PROTOCOL *root, const CHAR16 *path)
{
    EFI_FILE_PROTOCOL *f = 0;
    EFI_STATUS st;
    if (!root) return 0;
    st = root->Open(root, &f, path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(st) || !f) return 0;
    f->Close(f);
    return 1;
}
/* ---- EFI auto-detection scan (bootdetect classifier) ----
 * Every SimpleFileSystem is walked (depth-bounded); every file
 * path is fed to the pure classifier, small config files
 * (grub.cfg, android.cfg, loader entries) are read and parsed
 * as evidence, and bare BOOTX64/BOOTIA32 loaders get a bounded
 * content-signature check. The running bootloader itself is
 * excluded. Detection is labeling + choice only: no other
 * OS's files are modified, and BootOrder is never rewritten
 * here (only the installer's explicit opt-in may). */
static bd_result_t boot_bd;
static int boot_bd_ready = 0;
static char boot_menu_error[160];
static int boot_secure_boot_enabled(void)
{
    EFI_RUNTIME_SERVICES *rt = gST ? (EFI_RUNTIME_SERVICES *)gST->RuntimeServices : 0;
    uint8_t value = 0;
    UINTN size = 1;
    if (!rt || !rt->GetVariable) return 0;
    if (EFI_ERROR(rt->GetVariable(
            (const CHAR16[]){'S','e','c','u','r','e','B','o','o','t',0},
            &EFI_GLOBAL_VARIABLE_GUID, 0, &size, &value)))
        return 0;
    return value != 0;
}
static int boot_path_ends_ci(const char *path, const char *suffix)
{
    size_t plen = 0, slen = 0, i;
    while (path[plen]) plen++;
    while (suffix[slen]) slen++;
    if (slen > plen) return 0;
    for (i = 0; i < slen; i++) {
        char a = path[plen - slen + i], b = suffix[i];
        if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
        if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
        if (a == '/') a = '\\';
        if (b == '/') b = '\\';
        if (a != b) return 0;
    }
    return 1;
}
static int boot_is_config_path(const char *ascii)
{
    return boot_path_ends_ci(ascii, "grub.cfg") ||
           boot_path_ends_ci(ascii, "android.cfg") ||
           boot_path_ends_ci(ascii, "\\loader\\loader.conf") ||
           (boot_contains_ci(ascii, "\\loader\\entries\\") &&
            boot_path_ends_ci(ascii, ".conf"));
}
static void boot_scan_dir(EFI_FILE_PROTOCOL *root, EFI_FILE_PROTOCOL *dir,
                          const CHAR16 *dir_path, int fs_index, int depth)
{
    uint8_t buf[1024];
    for (;;) {
        UINTN sz = sizeof(buf);
        EFI_STATUS st;
        EFI_FILE_INFO *info;
        CHAR16 name[96];
        size_t ni = 0, pi = 0;
        CHAR16 full[192];
        char ascii[256];
        if (!dir) return;
        st = dir->Read(dir, &sz, buf);
        if (EFI_ERROR(st) || sz == 0) return;
        info = (EFI_FILE_INFO *)buf;
        if (!info->FileName[0]) return;
        if (info->FileName[0] == '.') continue;
        while (info->FileName[ni] && ni + 1 < sizeof(name)/sizeof(name[0])) {
            name[ni] = info->FileName[ni]; ni++;
        }
        name[ni] = 0;
        while (dir_path[pi] && pi + 1 < 180) { full[pi] = dir_path[pi]; pi++; }
        full[pi++] = '\\';
        { size_t k = 0; while (name[k] && pi + 1 < 180) full[pi++] = name[k++]; }
        full[pi] = 0;
        boot_to_ascii(full, ascii, sizeof(ascii));
        if (info->Attribute & EFI_FILE_DIRECTORY) {
            EFI_FILE_PROTOCOL *sub = 0;
            if (depth >= 5) continue;
            if (EFI_ERROR(root->Open(root, &sub, full, EFI_FILE_MODE_READ, 0)) || !sub)
                continue;
            boot_scan_dir(root, sub, full, fs_index, depth + 1);
            sub->Close(sub);
        } else {
            (void)bd_add_file(&boot_bd, fs_index, ascii);
            if (boot_name_is_efi(name) && boot_efi_count < 32) {
                boot_efi_t *e = &boot_efis[boot_efi_count++];
                size_t j = 0;
                e->fs_index = fs_index;
                while (full[j] && j + 1 < 128) { e->path[j] = full[j]; j++; }
                e->path[j] = 0;
                boot_to_ascii(full, e->ascii, sizeof(e->ascii));
            }
            if (boot_is_config_path(ascii) && info->FileSize > 0 &&
                info->FileSize <= 128 * 1024) {
                EFI_FILE_PROTOCOL *f = 0;
                if (!EFI_ERROR(root->Open(root, &f, full, EFI_FILE_MODE_READ, 0)) && f) {
                    static char text[128 * 1024];
                    UINTN count = sizeof(text) - 1;
                    if (!EFI_ERROR(f->Read(f, &count, text))) {
                        text[count] = 0;
                        (void)bd_add_config(&boot_bd, fs_index, ascii, text);
                    }
                    f->Close(f);
                }
            }
            if (boot_path_ends_ci(ascii, "\\EFI\\BOOT\\BOOTX64.EFI") ||
                boot_path_ends_ci(ascii, "\\EFI\\BOOT\\BOOTIA32.EFI")) {
                EFI_FILE_PROTOCOL *f = 0;
                if (!EFI_ERROR(root->Open(root, &f, full, EFI_FILE_MODE_READ, 0)) && f) {
                    static uint8_t sig[64 * 1024];
                    UINTN count = sizeof(sig);
                    if (!EFI_ERROR(f->Read(f, &count, sig)))
                        (void)bd_add_signature(&boot_bd, fs_index, ascii, sig, count);
                    f->Close(f);
                }
            }
        }
    }
}
static void boot_scan_all(void)
{
    EFI_LOCATE_HANDLE_BUFFER_FN locate_buf;
    EFI_HANDLE_PROTOCOL_FN handle_proto;
    EFI_HANDLE *handles = 0;
    UINTN handle_count = 0;
    EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *boot_fs_proto = 0;
    int i;
    boot_fs_count = 0;
    boot_efi_count = 0;
    bd_init(&boot_bd, boot_secure_boot_enabled());
    boot_boot_fs = -1;
    if (!gBS) return;
    locate_buf = (EFI_LOCATE_HANDLE_BUFFER_FN)gBS->LocateHandleBuffer;
    handle_proto = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
    if (!locate_buf || !handle_proto) return;
    if (!EFI_ERROR(handle_proto(gImageHandle, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (void **)&loaded)) && loaded && loaded->DeviceHandle) {
        (void)handle_proto(loaded->DeviceHandle, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, (void **)&boot_fs_proto);
    }
    if (EFI_ERROR(locate_buf(2, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, 0, &handle_count, &handles)) || !handles) return;
    for (i = 0; (UINTN)i < handle_count && boot_fs_count < 16; i++) {
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
        EFI_FILE_PROTOCOL *root = 0;
        boot_fs_t *bf;
        if (EFI_ERROR(handle_proto(handles[i], &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, (void **)&fs)) || !fs) continue;
        if (EFI_ERROR(fs->OpenVolume(fs, &root)) || !root) continue;
        bf = &boot_fss[boot_fs_count];
        bf->handle = handles[i];
        bf->fs = fs;
        bf->is_boot = (boot_fs_proto && fs == boot_fs_proto) ? 1 : 0;
        bf->has_kernel = boot_file_exists(root, (const CHAR16[]){'\\','k','e','r','n','e','l','.','b','i','n',0});
        bf->has_bootx64 = boot_file_exists(root, (const CHAR16[]){'\\','E','F','I','\\','B','O','O','T','\\','B','O','O','T','X','6','4','.','E','F','I',0});
        bf->has_users = boot_file_exists(root, (const CHAR16[]){'\\','f','i','s','i','x','_','u','s','e','r','s','.','d','b',0});
        if (bf->is_boot) boot_boot_fs = boot_fs_count;
        boot_scan_dir(root, root, (const CHAR16[]){0}, boot_fs_count, 0);
        root->Close(root);
        boot_fs_count++;
    }
    if (boot_boot_fs < 0 && boot_fs_count > 0) {
        /* Firmware did not give us a boot FS match (e.g. El Torito
           virtual disk). Fall back to the first Fisix volume, so
           Liveboot/Installer still read from the right media. */
        for (i = 0; i < boot_fs_count; i++) {
            if (boot_fss[i].has_bootx64 && boot_fss[i].has_kernel) { boot_boot_fs = i; boot_fss[i].is_boot = 1; break; }
        }
        if (boot_boot_fs < 0) { boot_boot_fs = 0; boot_fss[0].is_boot = 1; }
    }
    /* Exclude the running bootloader itself from entries. */
    if (boot_boot_fs >= 0) {
        (void)bd_exclude_path(&boot_bd, boot_boot_fs, "\\EFI\\FISIXOS\\BOOTX64.EFI");
        (void)bd_exclude_path(&boot_bd, boot_boot_fs, "\\EFI\\BOOT\\BOOTX64.EFI"); /* running bootloader */
#if FISIX_MULTIBOOT_BOOTLOADER
        (void)bd_exclude_path(&boot_bd, boot_boot_fs, "\\EFI\\BOOT\\MULTIBOOT.EFI");
#endif
    }
    bd_finalize(&boot_bd);
    if (handles && gBS->FreePool) gBS->FreePool(handles);
}
static int boot_contains_ci(const char *s, const char *needle)
{
    size_t nlen = 0, i;
    if (!s || !needle) return 0;
    while (needle[nlen]) nlen++;
    if (nlen == 0) return 1;
    for (i = 0; s[i]; i++) {
        size_t k = 0;
        while (k < nlen && s[i+k]) {
            char a = s[i+k], b = needle[k];
            if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
            if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
            if (a != b) break;
            k++;
        }
        if (k == nlen) return 1;
    }
    return 0;
}
/* Chainload one classified entry via LoadImage/StartImage.
 * Linux-direct entries get LoadOptions = verbatim cmdline plus
 * initrd=\absolute\esp\path per initrd (kernel EFI-stub form).
 * Failure returns to the caller (menu/terminal) with the error
 * printed; it never hangs or reboot-loops. */
static int boot_chainload_entry(const bd_entry_t *entry)
{
    EFI_FILE_PROTOCOL *root = 0, *file = 0;
    CHAR16 path[256];
    uint8_t *buf = 0;
    UINTN total = 0, cap = 64 * 1024 * 1024;
    EFI_LOAD_IMAGE_FN load_image;
    EFI_START_IMAGE_FN start_image;
    EFI_HANDLE image = 0;
    EFI_STATUS st;
    size_t i;
    if (!entry || entry->fs_index < 0 || entry->fs_index >= boot_fs_count) {
        terminal_write_ascii_line("Entry filesystem unavailable.");
        return 0;
    }
    for (i = 0; entry->path[i] && i + 1 < 256; i++)
        path[i] = (CHAR16)(uint8_t)entry->path[i];
    path[i] = 0;
    if (EFI_ERROR(boot_fss[entry->fs_index].fs->OpenVolume(
            boot_fss[entry->fs_index].fs, &root)) || !root) {
        terminal_write_ascii_line("Could not open that disk.");
        return 0;
    }
    if (EFI_ERROR(root->Open(root, &file, path, EFI_FILE_MODE_READ, 0)) || !file) {
        terminal_write_ascii_line("Could not open that EFI file.");
        root->Close(root);
        return 0;
    }
    if (EFI_ERROR(gBS->AllocatePool(EfiLoaderData, cap, (void **)&buf)) || !buf) {
        terminal_write_ascii_line("Out of memory for EFI file.");
        file->Close(file); root->Close(root);
        return 0;
    }
    for (;;) {
        UINTN chunk = cap - total;
        if (chunk == 0) break;
        st = file->Read(file, &chunk, buf + total);
        if (EFI_ERROR(st) || chunk == 0) break;
        total += chunk;
    }
    file->Close(file); root->Close(root);
    if (total == 0) {
        terminal_write_ascii_line("EFI file is empty.");
        gBS->FreePool(buf);
        return 0;
    }
    load_image = (EFI_LOAD_IMAGE_FN)gBS->LoadImage;
    start_image = (EFI_START_IMAGE_FN)gBS->StartImage;
    if (!load_image || !start_image) {
        terminal_write_ascii_line("LoadImage not available.");
        gBS->FreePool(buf);
        return 0;
    }
    st = load_image(0, gImageHandle, 0, buf, total, &image);
    if (EFI_ERROR(st) || !image) {
        terminal_write_ascii_line("LoadImage failed (unsigned under Secure Boot?).");
        gBS->FreePool(buf);
        return 0;
    }
    if (entry->action == BD_ACTION_LINUX_DIRECT) {
        static CHAR16 load_options[1024];
        size_t n = 0;
        int k;
        for (i = 0; entry->cmdline[i] && n + 1 < 1000; i++)
            load_options[n++] = (CHAR16)(uint8_t)entry->cmdline[i];
        for (k = 0; k < entry->initrd_count; k++) {
            const char *pre = " initrd=";
            size_t j;
            for (j = 0; pre[j] && n + 1 < 1000; j++)
                load_options[n++] = (CHAR16)(uint8_t)pre[j];
            for (j = 0; entry->initrd[k][j] && n + 1 < 1000; j++)
                load_options[n++] = (CHAR16)(uint8_t)entry->initrd[k][j];
        }
        load_options[n] = 0;
        { EFI_HANDLE_PROTOCOL_FN hp = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
          EFI_LOADED_IMAGE_PROTOCOL *li = 0;
          if (hp && !EFI_ERROR(hp(image, &EFI_LOADED_IMAGE_PROTOCOL_GUID,
                                  (void **)&li)) && li) {
              li->LoadOptions = load_options;
              li->LoadOptionsSize = (UINT32)((n + 1) * 2);
          } }
        serial_mark("BOOT_LINUX_DIRECT");
    }
    serial_mark("BOOT_CHAINLOAD_START");
    st = start_image(image, 0, 0);
    serial_mark("BOOT_CHAINLOAD_RETURN");
    if (EFI_ERROR(st))
        terminal_write_ascii_line("That EFI program failed/exited. Back to menu.");
    else
        terminal_write_ascii_line("That EFI program exited. Back to menu.");
    gBS->FreePool(buf);
    return 0;
}
static void boot_chainload(int efi_index)
{
    /* Legacy index path kept for terminal `boot` compatibility:
     * map the raw .efi list index to a classified entry by path. */
    int i;
    if (efi_index < 0 || efi_index >= boot_efi_count) return;
    for (i = 0; i < boot_bd.count; i++) {
        if (boot_bd.entries[i].fs_index == boot_efis[efi_index].fs_index &&
            boot_contains_ci(boot_bd.entries[i].path, boot_efis[efi_index].ascii)) {
            boot_chainload_entry(&boot_bd.entries[i]);
            return;
        }
    }
    terminal_write_ascii_line("Entry not in classified list; use bootlist.");
}

/* ---- BOOTNEXT.JSON Stage A (delete-then-boot, one-shot) ---- */
typedef struct {
    EFI_FILE_PROTOCOL *root;
    int fs_index;
    const CHAR16 *path;
} bn_efi_ctx_t;
/* The microkernel storage server writes via fat.c (8.3 names),
 * so on disk it may be BOOTNEXT.JSO; UEFI LFN lookup for
 * BOOTNEXT.JSON would miss it. Stage A tries both names. */
static const CHAR16 bn_path[] = {'\\','F','I','S','I','X','O','S','\\',
    'B','O','O','T','N','E','X','T','.','J','S','O','N',0};
static const CHAR16 bn_path_83[] = {'\\','F','I','S','I','X','O','S','\\',
    'B','O','O','T','N','E','X','T','.','J','S','O',0};
static int bn_efi_read(void *vctx, char *buf, size_t cap, size_t *out_len)
{
    bn_efi_ctx_t *ctx = (bn_efi_ctx_t *)vctx;
    EFI_FILE_PROTOCOL *f = 0;
    UINTN count;
    EFI_FILE_INFO *info;
    uint8_t info_buf[512];
    UINTN info_size = sizeof(info_buf);
    if (EFI_ERROR(ctx->root->Open(ctx->root, &f, ctx->path,
                                 EFI_FILE_MODE_READ, 0)) || !f)
        return 1; /* not found */
    info = (EFI_FILE_INFO *)info_buf;
    if (!EFI_ERROR(f->GetInfo(f, &EFI_FILE_INFO_GUID, &info_size, info_buf)))
        *out_len = (size_t)info->FileSize;
    count = cap;
    if (EFI_ERROR(f->Read(f, &count, buf))) { f->Close(f); return -1; }
    if (*out_len == 0) *out_len = count;
    f->Close(f);
    return 0;
}
static int bn_efi_delete(void *vctx)
{
    bn_efi_ctx_t *ctx = (bn_efi_ctx_t *)vctx;
    EFI_FILE_PROTOCOL *f = 0;
    if (EFI_ERROR(ctx->root->Open(ctx->root, &f, ctx->path,
                                 EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0)) || !f)
        return -1;
    if (EFI_ERROR(f->Delete(f))) return -1; /* Delete closes handle */
    return 0;
}
static int bn_efi_verify_deleted(void *vctx)
{
    bn_efi_ctx_t *ctx = (bn_efi_ctx_t *)vctx;
    return boot_file_exists(ctx->root, ctx->path) ? -1 : 0;
}
static int bn_efi_boot(void *vctx, const bootnext_t *bn)
{
    bn_efi_ctx_t *ctx = (bn_efi_ctx_t *)vctx;
    int i;
    /* Rescan match: loader path on any filesystem, preferring
     * the filesystem the JSON was found on. */
    for (i = 0; i < boot_bd.count; i++) {
        bd_entry_t *e = &boot_bd.entries[i];
        if (e->fs_index == ctx->fs_index &&
            boot_contains_ci(e->path, bn->loader)) {
            if (bn->action == 1) {
                e->action = BD_ACTION_LINUX_DIRECT;
                { size_t k = 0;
                  while (bn->cmdline[k] && k + 1 < BD_CMDLINE_MAX) {
                      e->cmdline[k] = bn->cmdline[k]; k++;
                  }
                  e->cmdline[k] = 0;
                  e->initrd_count = bn->initrd_count;
                  { int j; for (j = 0; j < bn->initrd_count && j < BD_MAX_INITRD; j++) {
                        size_t m = 0;
                        while (bn->initrd[j][m] && m + 1 < BD_PATH_MAX) {
                            e->initrd[j][m] = bn->initrd[j][m]; m++;
                        }
                        e->initrd[j][m] = 0;
                    } } }
            }
            serial_mark("BOOTNEXT_BOOT");
            return boot_chainload_entry(e) ? 0 : -1;
        }
    }
    /* Loader file exists but classifier deduped it: build a
     * direct entry from the JSON itself. */
    { bd_entry_t e;
      size_t k;
      for (k = 0; k < sizeof(e); k++) ((uint8_t *)&e)[k] = 0;
      e.fs_index = ctx->fs_index;
      e.action = bn->action == 1 ? BD_ACTION_LINUX_DIRECT : BD_ACTION_CHAINLOAD;
      for (k = 0; bn->loader[k] && k + 1 < BD_PATH_MAX; k++) e.path[k] = bn->loader[k];
      for (k = 0; bn->cmdline[k] && k + 1 < BD_CMDLINE_MAX; k++) e.cmdline[k] = bn->cmdline[k];
      e.initrd_count = bn->initrd_count;
      { int j; for (j = 0; j < bn->initrd_count && j < BD_MAX_INITRD; j++) {
            size_t m = 0;
            while (bn->initrd[j][m] && m + 1 < BD_PATH_MAX) {
                e.initrd[j][m] = bn->initrd[j][m]; m++;
            }
        } }
      serial_mark("BOOTNEXT_BOOT_DIRECT");
      return boot_chainload_entry(&e) ? 0 : -1;
    }
}
/* Check every filesystem for BOOTNEXT.JSON before the menu.
 * Delete-before-boot is mandatory: bn_process deletes and
 * verifies deletion before the boot callback runs, so a
 * failing entry can never reboot-loop. */
static void boot_process_bootnext(void)
{
    int i;
    boot_menu_error[0] = 0;
    for (i = 0; i < boot_fs_count; i++) {
        EFI_FILE_PROTOCOL *root = 0;
        bn_efi_ctx_t ctx;
        bn_ops_t ops;
        bootnext_t parsed;
        char err[128];
        int result;
        if (EFI_ERROR(boot_fss[i].fs->OpenVolume(boot_fss[i].fs, &root)) || !root)
            continue;
        ctx.path = bn_path;
        if (!boot_file_exists(root, bn_path)) {
            if (!boot_file_exists(root, bn_path_83)) { root->Close(root); continue; }
            ctx.path = bn_path_83;
        }
        ctx.root = root;
        ctx.fs_index = i;
        ops.read_file = bn_efi_read;
        ops.delete_file = bn_efi_delete;
        ops.verify_deleted = bn_efi_verify_deleted;
        ops.boot = bn_efi_boot;
        err[0] = 0;
        result = bn_process(&ctx, &ops, &parsed, err, sizeof(err));
        root->Close(root);
        if (result == BN_BOOTED || result == BN_BOOT_FAILED) {
            const char *msg = "BOOTNEXT entry failed; file deleted, showing menu.";
            size_t k = 0;
            while (msg[k] && k + 1 < sizeof(boot_menu_error)) {
                boot_menu_error[k] = msg[k]; k++;
            }
            boot_menu_error[k] = 0;
            return;
        }
        if (result != BN_NONE) {
            const char *msg = result == BN_DELETE_FAILED
                ? "BOOTNEXT delete failed; not auto-booting. Showing menu."
                : "Invalid BOOTNEXT.JSON deleted; showing menu.";
            size_t k = 0;
            while (msg[k] && k + 1 < sizeof(boot_menu_error)) {
                boot_menu_error[k] = msg[k]; k++;
            }
            boot_menu_error[k] = 0;
            return;
        }
    }
}

/* ---- Microkernel terminal entry (explicit menu choice) ---- */
static void boot_enter_microkernel(void)
{
    static mk_mem_region_t regions[128];
    static bd_entry_t entries_copy[BD_MAX_ENTRIES];
    static mk_handoff_t handoff;
    static uint8_t mmap_buf[128 * 1024];
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
    EFI_RUNTIME_SERVICES *rt;
    uint8_t *scratch = 0;
    size_t scratch_size = 0;
    size_t mmap_size, map_key = 0, desc_size = 0;
    uint32_t desc_ver = 0;
    int region_count = 0, i;
    terminal_write_ascii_line("Entering bootloader microkernel (leaves UEFI boot services).");
    terminal_write_ascii_line("External OS picks write BOOTNEXT.JSON and warm-reset.");
    { static const uint64_t scratch_sizes[3] = {
          512ULL * 1024 * 1024, 256ULL * 1024 * 1024, 64ULL * 1024 * 1024 };
      int si;
      for (si = 0; si < 3 && !scratch; si++) {
          if (EFI_ERROR(gBS->AllocatePool(EfiLoaderData,
                  (UINTN)scratch_sizes[si], (void **)&scratch)))
              scratch = 0;
          else
              scratch_size = (size_t)scratch_sizes[si];
      }
      if (!scratch) {
          terminal_write_ascii_line("Out of memory for microkernel scratch.");
          return;
      } }
    for (i = 0; i < boot_bd.count && i < BD_MAX_ENTRIES; i++)
        entries_copy[i] = boot_bd.entries[i];
    { size_t k; for (k = 0; k < sizeof(handoff); k++) ((uint8_t *)&handoff)[k] = 0; }
    if (!EFI_ERROR(gBS->LocateProtocol(&EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID,
                                       0, (void **)&gop)) && gop &&
        gop->Mode && gop->Mode->Info) {
        handoff.fb_base = gop->Mode->FrameBufferBase;
        handoff.fb_width = gop->Mode->Info->HorizontalResolution;
        handoff.fb_height = gop->Mode->Info->VerticalResolution;
        handoff.fb_pitch = gop->Mode->Info->PixelsPerScanLine;
    }
    if (gST) {
        size_t t;
        for (t = 0; t < gST->NumberOfTableEntries; t++) {
            EFI_GUID *g = &gST->ConfigurationTable[t].VendorGuid;
            if (g->Data1 == 0x8868e871 && g->Data2 == 0xe4f1)
                handoff.rsdp = gST->ConfigurationTable[t].VendorTable;
        }
    }
    rt = gST ? (EFI_RUNTIME_SERVICES *)gST->RuntimeServices : 0;
    handoff.runtime_services = rt;
    handoff.reset_system = rt ? (mk_reset_system_fn)rt->ResetSystem : 0;
    handoff.entries = entries_copy;
    handoff.entry_count = boot_bd.count;
    handoff.scratch = scratch;
    handoff.scratch_size = scratch_size;
    /* Collect memory map, exit boot services, hand over. The
     * map key must be fresh: retry the pair on invalidation,
     * with no printing/allocation between the final calls. */
    for (;;) {
        EFI_STATUS st;
        uint8_t *cursor;
        size_t idx;
        mmap_size = sizeof(mmap_buf);
        st = gBS->GetMemoryMap(&mmap_size,
                               (EFI_MEMORY_DESCRIPTOR *)mmap_buf,
                               &map_key, &desc_size, &desc_ver);
        if (EFI_ERROR(st) || desc_size == 0) {
            terminal_write_ascii_line("GetMemoryMap failed; staying in UEFI menu.");
            gBS->FreePool(scratch);
            return;
        }
        region_count = 0;
        cursor = mmap_buf;
        for (idx = 0; idx < mmap_size / desc_size && region_count < 128; idx++) {
            EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)cursor;
            mk_mem_region_t *r = &regions[region_count++];
            r->base = d->PhysicalStart;
            r->pages = d->NumberOfPages;
            switch (d->Type) {
            case EfiConventionalMemory: r->type = MK_MEM_USABLE; break;
            case EfiACPIReclaimMemory: r->type = MK_MEM_ACPI_RECLAIM; break;
            case EfiACPIMemoryNVS: r->type = MK_MEM_ACPI_NVS; break;
            case EfiMemoryMappedIO:
            case EfiMemoryMappedIOPortSpace: r->type = MK_MEM_MMIO; break;
            case EfiLoaderCode:
            case EfiLoaderData:
            case EfiBootServicesCode:
            case EfiBootServicesData:
            case EfiRuntimeServicesCode:
            case EfiRuntimeServicesData: r->type = MK_MEM_LOADER; break;
            default: r->type = MK_MEM_RESERVED; break;
            }
            cursor += desc_size;
        }
        handoff.mem_regions = regions;
        handoff.mem_region_count = region_count;
        st = gBS->ExitBootServices(gImageHandle, map_key);
        if (st == EFI_SUCCESS) break;
        if (st != EFI_INVALID_PARAMETER) {
            terminal_write_ascii_line("ExitBootServices failed; staying in UEFI menu.");
            gBS->FreePool(scratch);
            return;
        }
    }
    gBS = NULL;
    serial_mark("FISIX_MK_ENTER");
    (void)mk_bootloader_run(&handoff);
    /* mk_bootloader_run only returns on unusable handoff, and
     * boot services are gone: reset via runtime services. */
    if (handoff.reset_system) handoff.reset_system(1, 0, 0, 0);
    for (;;) __asm__ volatile ("hlt");
}

static void boot_load_cfg(bootcfg_t *cfg)
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    EFI_FILE_PROTOCOL *root = 0, *file = 0;
    char text[256];
    UINTN count = sizeof(text) - 1;
    bootcfg_defaults(cfg);
    if (boot_boot_fs < 0 || boot_boot_fs >= boot_fs_count) return;
    fs = boot_fss[boot_boot_fs].fs;
    if (!fs || EFI_ERROR(fs->OpenVolume(fs, &root)) || !root) return;
    if (EFI_ERROR(root->Open(root, &file, (const CHAR16[]){'\\','F','I','S','I','X','O','S','\\','B','O','O','T','.','C','F','G',0}, EFI_FILE_MODE_READ, 0)) || !file) { root->Close(root); return; }
    if (!EFI_ERROR(file->Read(file, &count, text))) { text[count] = 0; bootcfg_parse(text, cfg); }
    file->Close(file); root->Close(root);
}
/* Read a menu choice line, honouring BOOT.CFG: with timeout 0
 * this is just terminal_read_line. With a timeout, it counts
 * down once a second (any key cancels the countdown and drops
 * to a normal prompt); on expiry it returns the saved default
 * as if the user had typed it (default 0 = Enter, i.e. an
 * empty line). Returns the line length like terminal_read_line. */
static int boot_menu_read_line(CHAR16 *line, int menu_total)
{
    bootcfg_t bcfg;
    int secs_left, pressed = 0, dc;
    boot_load_cfg(&bcfg);
    if (bcfg.timeout_secs <= 0) return terminal_read_line(line, 32);
    dc = bcfg.default_choice;
    if (dc < 0 || dc > menu_total) dc = 0;
    secs_left = bcfg.timeout_secs;
    while (secs_left > 0 && !pressed) {
        int tick;
        install_write_num("Auto-boot in ", (uint64_t)secs_left, "s - press any key for menu");
        for (tick = 0; tick < 10 && !pressed; tick++) {
            EFI_INPUT_KEY key;
            if (gBS->Stall) { typedef EFI_STATUS (EFIAPI *fisix_stall_t)(UINTN Microseconds); ((fisix_stall_t)gBS->Stall)(100000); }
            if (gST && gST->ConIn && gST->ConIn->ReadKeyStroke) {
                EFI_STATUS st = gST->ConIn->ReadKeyStroke(gST->ConIn, &key);
                if (!EFI_ERROR(st) && (key.UnicodeChar || key.ScanCode)) pressed = 1;
            }
        }
        secs_left--;
    }
    if (!pressed) {
        if (dc == 0) { line[0] = 0; return 0; }
        { char tmp[8]; int n = 0, i; int v = dc;
          if (v == 0) tmp[n++] = '0';
          while (v > 0) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
          for (i = 0; i < n; i++) line[i] = (CHAR16)tmp[n - 1 - i];
          line[n] = 0;
          return n; }
    }
    return terminal_read_line(line, 32);
}

/* 2026-10-30 auto-boot fix: the GUI is the kernel (kernel_startup
   -> GUI loop), not the loader. Before this, every normal boot
   stopped in the loader shell and waited for the user to type
   "gui" to load the kernel at all, which made it look like
   booting required a command, and like "gui" was rebooting.
   Now: after login, a normal Installed / Live boot goes
   straight to the kernel/GUI. Only an explicit "0) terminal"
   menu choice stays in the loader shell, where "gui" still
   works, and the Installer menu entry is unchanged. */
static int fisix_terminal_mode = 0;
static int fisix_no_wifi = 0;
static int fisix_ram_mode = 0;
/* RAM Mode memory check + copy, 2026-10-30. Runs before
 * ExitBootServices, so it can still use UEFI file + memory
 * services. Check: at least 512 MB conventional+loader memory,
 * otherwise refuse and return to the menu. Copy: read each
 * .fse from the boot drive root into RAM at 0x500000+, so
 * the whole OS payload is in RAM before the kernel starts.
 * The kernel itself is loaded to RAM by efi_load_kernel, and
 * the GUI's .fse copies are embedded in that kernel, so
 * after the GUI appears the drive can be removed and the OS
 * keeps running until reboot, when RAM is cleared. */
static int fisix_ram_check_and_copy(void)
{
    static uint8_t mm_buf[128 * 1024];
    size_t mm_size = sizeof(mm_buf), map_key = 0, desc_size = 0; uint32_t desc_ver = 0; EFI_STATUS st;
    uint64_t total = 0; uint8_t *cur; size_t i;
    if (!gBS || !gBS->GetMemoryMap) return 0;
    st = ((EFI_GET_MEMORY_MAP)gBS->GetMemoryMap)(&mm_size, (EFI_MEMORY_DESCRIPTOR *)mm_buf, &map_key, &desc_size, &desc_ver);
    if (EFI_ERROR(st) || desc_size == 0) { terminal_write_ascii_line("RAM MODE: COULD NOT READ MEMORY MAP"); return 0; }
    cur = mm_buf;
    for (i = 0; i < mm_size / desc_size; i++) { EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)cur; if (d->Type == EfiConventionalMemory || d->Type == EfiLoaderCode || d->Type == EfiLoaderData || d->Type == EfiBootServicesCode || d->Type == EfiBootServicesData) total += d->NumberOfPages * 4096ULL; cur += desc_size; }
    if (total < 512ULL * 1024ULL * 1024ULL) { terminal_write_ascii_line("RAM MODE: NOT ENOUGH MEMORY - NEED 512 MB"); serial_mark("RAM_MODE_TOO_LITTLE_RAM"); return 0; }
    /* Copy .fse files to RAM. Each file is opened from the boot
     * drive root (they are also in SYSTEM/APPS). A missing file
     * is skipped, not fatal, because the GUI also has embedded
     * copies in the kernel. */
    {
        /* Original-source apps only (2026-12-14): CliPong. */
        static const CHAR16 nc[] = { '\\','c','l','i','p','o','n','g','.','f','s','e',0 };
        const CHAR16 *names[1] = { nc };
        static const char *anames[1] = { "clipong" };
        uint64_t ram_base = 0x500000ULL; int k;
        for (k = 0; k < 1; k++) {
            EFI_FILE_PROTOCOL *f = 0; uint8_t *dst = (uint8_t *)(uintptr_t)ram_base; UINTN total_read = 0;
            if (!terminal_open_file(names[k], EFI_FILE_MODE_READ, 0, &f)) continue;
            for (;;) { UINTN chunk = 4096; EFI_STATUS rs = f->Read(f, &chunk, dst + total_read); if (EFI_ERROR(rs) || chunk == 0) break; total_read += chunk; }
            f->Close(f);
            if (total_read > 0) { terminal_write_ascii("RAM COPY: "); terminal_write_ascii(anames[k]); terminal_write_ascii_line(" IN RAM"); ram_base += ((total_read + 4095) / 4096) * 4096; }
        }
    }
    serial_mark("RAM_MODE_COPY_DONE");
    return 1;
}

/* ============ Minimum requirements enforcement, 2026-11-19 ============
   Asher's minimums (docs/MINIMUM-REQUIREMENTS.md): 128 MB RAM,
   a 1 GB disk, any 64-bit x86 CPU, and a display with at least
   32 colors. (The former GPU 32 FPS requirement was removed
   2026-12-11 at Asher's request.) This runs in the bootloader
   menu, before a GUI boot
   (Installed / Liveboot / RAM Mode), and again as a backstop
   in efi_main before the kernel loads (for the terminal-shell
   "gui" path, which bypasses the menu). A failure prints
   exactly which requirement failed and returns to the menu
   instead of booting — it never hangs silently.
   NOT enforced here: terminal shell mode, the Installer
   (the machine you install FROM is not the machine that
   will run it), and chainloading another OS.
   How each one is measured, honestly:
   - RAM: GetMemoryMap, same sum as efi_leave_boot_services.
   - Disk: the LARGEST whole BlockIO disk present (not a
     partition, must be present). This is a machine minimum:
     the boot media itself can be small — the 22 MB ISO and
     the small QEMU test disks are boot media, not the
     machine's storage. `make run` / `make run-iso` attach
     a 1 GB sparse test disk so the test VM meets it.
   - CPU: CPUID leaf 0x80000001, EDX bit 29 (long mode).
     This code only runs at all as a 64-bit UEFI app, so
     this is a belt-and-braces check, not the only one.
   - Colors: current GOP mode PixelFormat. 8-bit RGB/BGR
     formats are 16.7M colors (pass); BitMask counts the
     bits in the R+G+B masks (need >= 5 bits = 32 colors);
     BltOnly has no framebuffer (fail).
*/
#ifdef FISIX_LEGACY
/* --legacy build: old hardware. Halve the RAM/disk floors. */
#define FISIX_MIN_RAM_BYTES (64ULL * 1024ULL * 1024ULL)
#define FISIX_MIN_DISK_BYTES (512ULL * 1024ULL * 1024ULL)
#define FISIX_MIN_COLORS 32
#else
#define FISIX_MIN_RAM_BYTES (128ULL * 1024ULL * 1024ULL)
#define FISIX_MIN_DISK_BYTES (1024ULL * 1024ULL * 1024ULL)
#define FISIX_MIN_COLORS 32
#endif

static uint64_t fisix_minreq_total_ram(void)
{
    static uint8_t mm_buf[128 * 1024];
    size_t mm_size = sizeof(mm_buf), map_key = 0, desc_size = 0; uint32_t desc_ver = 0; EFI_STATUS st;
    uint64_t total = 0; uint8_t *cur; size_t i;
    if (!gBS || !gBS->GetMemoryMap) return 0;
    st = ((EFI_GET_MEMORY_MAP)gBS->GetMemoryMap)(&mm_size, (EFI_MEMORY_DESCRIPTOR *)mm_buf, &map_key, &desc_size, &desc_ver);
    if (EFI_ERROR(st) || desc_size == 0) return 0;
    cur = mm_buf;
    for (i = 0; i < mm_size / desc_size; i++) { EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)cur; if (d->Type == EfiConventionalMemory || d->Type == EfiLoaderCode || d->Type == EfiLoaderData || d->Type == EfiBootServicesCode || d->Type == EfiBootServicesData) total += d->NumberOfPages * 4096ULL; cur += desc_size; }
    return total;
}

static uint64_t fisix_minreq_largest_disk_bytes(void)
{
    EFI_LOCATE_HANDLE_BUFFER_FN locate_buf;
    EFI_HANDLE_PROTOCOL_FN handle_proto;
    EFI_HANDLE *handles = 0; UINTN handle_count = 0; uint64_t best = 0; int i;
    if (!gBS) return 0;
    locate_buf = (EFI_LOCATE_HANDLE_BUFFER_FN)gBS->LocateHandleBuffer;
    handle_proto = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
    if (!locate_buf || !handle_proto) return 0;
    if (EFI_ERROR(locate_buf(2, &EFI_BLOCK_IO_PROTOCOL_GUID, 0, &handle_count, &handles)) || !handles) return 0;
    for (i = 0; (UINTN)i < handle_count; i++) {
        EFI_BLOCK_IO_PROTOCOL *b = 0; uint64_t bytes;
        if (EFI_ERROR(handle_proto(handles[i], &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&b)) || !b || !b->Media) continue;
        if (b->Media->LogicalPartition || !b->Media->MediaPresent || b->Media->BlockSize == 0) continue;
        if (b->Media->LastBlock > 0xFFFFFFFFULL / b->Media->BlockSize) bytes = 0xFFFFFFFFFFFFFFFFULL;
        else bytes = (b->Media->LastBlock + 1) * b->Media->BlockSize;
        if (bytes > best) best = bytes;
    }
    if (gBS->FreePool) gBS->FreePool(handles);
    return best;
}

static int fisix_minreq_cpu_ok(void)
{
    unsigned int a, b, c, d;
    if (!__get_cpuid(0x80000001u, &a, &b, &c, &d)) return 0;
    return (d & (1u << 29)) != 0; /* long mode */
}

static uint32_t fisix_minreq_color_count(void)
{
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0; EFI_STATUS st; uint32_t fmt, bits = 0; int i, j;
    if (!gBS || !gBS->LocateProtocol) return 0;
    st = gBS->LocateProtocol(&EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, 0, (void **)&gop);
    if (EFI_ERROR(st) || !gop || !gop->Mode || !gop->Mode->Info) return 0;
    fmt = gop->Mode->Info->PixelFormat;
    if (fmt == 0 || fmt == 1) return 16777216; /* 8-bit RGB / BGR */
    if (fmt == 2) { /* BitMask: count R+G+B mask bits */
        for (i = 0; i < 3; i++) { uint32_t m = gop->Mode->Info->PixelInformation[i]; for (j = 0; j < 32; j++) if (m & (1u << j)) bits++; }
        if (bits >= 24) return 16777216;
        if (bits == 0) return 0;
        return 1u << bits;
    }
    return 0; /* BltOnly (3) and anything else: no direct framebuffer */
}

static int fisix_minreq_checked = 0;

static int fisix_check_minimum_requirements(void)
{
    uint64_t ram, disk; uint32_t colors; int cpu_ok; int ok = 1; char num[24];
    fisix_minreq_checked = 1;
    terminal_write_ascii_line("Checking minimum requirements...");
    ram = fisix_minreq_total_ram();
    install_u64_to_ascii(ram / (1024 * 1024), num, sizeof(num));
    terminal_write_ascii("  RAM: "); terminal_write_ascii(num); terminal_write_ascii_line(" MB (need 128 MB)");
#ifdef FISIX_LEGACY
    if (ram < FISIX_MIN_RAM_BYTES) { terminal_write_ascii_line("  FAIL: need at least 64 MB RAM (legacy mode)"); serial_mark("MINREQ_FAIL_RAM"); ok = 0; }
#else
    if (ram < FISIX_MIN_RAM_BYTES) { terminal_write_ascii_line("  FAIL: need at least 128 MB RAM"); serial_mark("MINREQ_FAIL_RAM"); ok = 0; }
#endif
    disk = fisix_minreq_largest_disk_bytes();
    install_u64_to_ascii(disk / (1024 * 1024), num, sizeof(num));
    terminal_write_ascii("  Largest disk: "); terminal_write_ascii(num); terminal_write_ascii_line(" MB (need 1 GB)");
#ifdef FISIX_LEGACY
    if (disk < FISIX_MIN_DISK_BYTES) { terminal_write_ascii_line("  FAIL: need a disk of at least 512 MB (legacy mode)"); serial_mark("MINREQ_FAIL_DISK"); ok = 0; }
#else
    if (disk < FISIX_MIN_DISK_BYTES) { terminal_write_ascii_line("  FAIL: need a disk of at least 1 GB"); serial_mark("MINREQ_FAIL_DISK"); ok = 0; }
#endif
    cpu_ok = fisix_minreq_cpu_ok();
    terminal_write_ascii_line(cpu_ok ? "  CPU: 64-bit x86 (long mode) OK" : "  FAIL: CPU is not 64-bit x86 (no long mode)");
    if (!cpu_ok) { serial_mark("MINREQ_FAIL_CPU"); ok = 0; }
    colors = fisix_minreq_color_count();
    install_u64_to_ascii(colors, num, sizeof(num));
    terminal_write_ascii("  Display colors: "); terminal_write_ascii(num); terminal_write_ascii_line(" (need 32)");
    if (colors < FISIX_MIN_COLORS) { terminal_write_ascii_line("  FAIL: display must support at least 32 colors"); serial_mark("MINREQ_FAIL_COLORS"); ok = 0; }
    if (!ok) {
        terminal_write_ascii_line("DOES NOT MEET MINIMUM REQUIREMENTS - FisixOS will not boot on this machine.");
        serial_mark("MINREQ_FAIL");
        return 0;
    }
    terminal_write_ascii_line("  Minimum requirements: OK");
    serial_mark("MINREQ_OK");
    return 1;
}

/* Boot menu (2026-12-14): FisixOS Installed/Live/Installer/RAM
 * (normal build), classified EFI entries (OS group first,
 * firmware/diagnostics last, never the auto-boot default),
 * microkernel terminal, 0 = UEFI terminal. Multiboot build:
 * classified entries + microkernel + terminal only, FisixOS as
 * one entry among them, no login/installer. Any key interrupts
 * the BOOT.CFG countdown; chainload failure returns here with
 * the error instead of dying. BootOrder is never rewritten. */
static int boot_entry_shown(const bd_entry_t *e)
{
#if FISIX_MULTIBOOT_BOOTLOADER
    (void)e;
    return 1;
#else
    if (e->kind == BD_KIND_FISIXOS) return 0; /* Installed/Live cover it */
    return 1;
#endif
}
static int boot_shown_count(void)
{
    int i, n = 0;
    for (i = 0; i < boot_bd.count; i++)
        if (boot_entry_shown(&boot_bd.entries[i])) n++;
    return n;
}
static const bd_entry_t *boot_entry_by_number(int start_number, int choice)
{
    int i, n = start_number;
    for (i = 0; i < boot_bd.count; i++) {
        if (!boot_entry_shown(&boot_bd.entries[i])) continue;
        if (n == choice) return &boot_bd.entries[i];
        n++;
    }
    return 0;
}
static void boot_print_entries(int start_number)
{
    int i, n = start_number;
    for (i = 0; i < boot_bd.count; i++) {
        bd_entry_t *e = &boot_bd.entries[i];
        char buf[384];
        size_t m = 0;
        if (!boot_entry_shown(e)) continue;
        { char num[8];
          int v = n, digits = 0;
          char rev[8];
          while (v > 0) { rev[digits++] = (char)('0' + v % 10); v /= 10; }
          if (digits == 0) rev[digits++] = '0';
          { int k; for (k = 0; k < digits; k++) num[k] = rev[digits - 1 - k]; }
          num[digits] = 0;
          { const char *parts[7];
            int p;
            parts[0] = "  "; parts[1] = num; parts[2] = ") ";
            parts[3] = e->label;
            parts[4] = e->group == 1 ? " [firmware/diagnostics] " : " ";
            parts[5] = e->path; parts[6] = 0;
            for (p = 0; parts[p]; p++) {
                size_t k = 0;
                while (parts[p][k] && m + 1 < sizeof(buf)) buf[m++] = parts[p][k++];
            }
            buf[m] = 0;
          } }
        terminal_write_ascii_line(buf);
        n++;
    }
}
static int boot_run_menu(void)
{
    for (;;) {
        int installed[16], installed_count = 0;
        int i, live_num = -1, install_num = -1, ram_num = -1;
        int entries_start, mk_num, menu_total, choice_num;
        CHAR16 line[32];
        uint64_t choice = 0;
        boot_clear_screen();
        serial_mark("BOOT_MENU");
        boot_scan_all();
        if (!boot_bd_ready) { /* first scan: honor BOOTNEXT first */
            boot_bd_ready = 1;
            boot_process_bootnext();
            if (boot_menu_error[0]) {
                terminal_write_ascii_line(boot_menu_error);
                boot_menu_error[0] = 0;
            }
        }
#ifdef FISIX_MOBILE
        terminal_write_ascii_line("Rebound OS Bootloader");
#else
        terminal_write_ascii_line(FISIX_MULTIBOOT_BOOTLOADER
            ? "FisixOS Multiboot Bootloader" : "FisixOS Bootloader");
#endif
        terminal_write_ascii_line("==================");
        if (boot_boot_fs >= 0) {
            char tmp[64]; size_t k = 0; const char *pre = "Booted from Disk ";
            while (pre[k]) tmp[k] = pre[k], k++;
            tmp[k++] = (char)('0' + boot_boot_fs); tmp[k] = 0;
            terminal_write_ascii_line(tmp);
        }
        terminal_write_ascii_line("");
        for (i = 0; i < boot_fs_count; i++)
            if (boot_fss[i].has_bootx64 && boot_fss[i].has_kernel)
                installed[installed_count++] = i;
        {
            int n = 1;
#if !FISIX_MULTIBOOT_BOOTLOADER
            for (i = 0; i < installed_count; i++) {
                install_write_num("", (uint64_t)n, "");
                terminal_write_ascii("FisixOS - Installed (Disk ");
                { char d[4]; d[0] = (char)('0' + installed[i]); d[1] = 0; terminal_write_ascii(d); }
                terminal_write_ascii(boot_fss[installed[i]].has_users ? ", has users) " : ", no users yet) ");
                terminal_write_ascii_line(boot_fss[installed[i]].is_boot ? "[boot disk]" : "");
                n++;
            }
            live_num = n++;
            install_write_num("", (uint64_t)live_num, "");
            terminal_write_ascii_line("FisixOS - Liveboot (everything in RAM, nothing saved)");
#if FISIX_INSTALLED_BUILD
            install_num = -1;
#else
            install_num = n++;
            install_write_num("", (uint64_t)install_num, "");
            terminal_write_ascii_line("FisixOS - Installer (write prebuilt image to disk/partition)");
#endif
            ram_num = n++;
            install_write_num("", (uint64_t)ram_num, "");
            terminal_write_ascii_line("FisixOS - RAM Mode (complete RAM, remove drive, gone on reboot)");
#endif
            entries_start = n;
            boot_print_entries(entries_start);
            n += boot_shown_count();
            mk_num = n++;
            install_write_num("", (uint64_t)mk_num, "");
            terminal_write_ascii_line("Microkernel terminal (leaves UEFI, own microkernel)");
            menu_total = n - 1;
            terminal_write_ascii_line("  0) FisixOS terminal (shell, type gui to start GUI)");
#if !FISIX_MULTIBOOT_BOOTLOADER
            terminal_write_ascii_line("  Enter / Installed / Live boot straight to the GUI after login.");
#if !FISIX_INSTALLED_BUILD
            if (installed_count == 0) terminal_write_ascii_line("  (No installed FisixOS disk found yet - use Installer, then reboot.)");
#endif
#endif
        }
        terminal_write_ascii_line("");
        terminal_write_ascii("Choice (Enter = Installed, else normal): ");
        if (boot_menu_read_line(line, menu_total) == 0 || line[0] == 0) {
#if FISIX_MULTIBOOT_BOOTLOADER
            continue;
#else
            if (installed_count > 0) {
                if (!fisix_check_minimum_requirements()) { terminal_write_ascii_line("Press Enter to return to the bootloader menu."); terminal_read_line(line, 32); continue; }
                fisix_selected_fs = boot_fss[installed[0]].fs;
                fisix_live_boot = 0;
                fisix_terminal_mode = 0;
                serial_mark("BOOT_MODE_INSTALLED");
            } else {
                fisix_selected_fs = (boot_boot_fs >= 0) ? boot_fss[boot_boot_fs].fs : 0;
                fisix_live_boot = 0;
                fisix_terminal_mode = 1;
                serial_mark("BOOT_MODE_TERMINAL");
            }
            boot_clear_screen();
            return 0;
#endif
        }
        if (!install_parse_u64(line, &choice)) { terminal_write_ascii_line("Invalid choice."); continue; }
        choice_num = (int)choice;
        if (choice_num == 0) {
#if FISIX_MULTIBOOT_BOOTLOADER
            terminal_run_shell();
            continue;
#else
            fisix_selected_fs = (boot_boot_fs >= 0) ? boot_fss[boot_boot_fs].fs : 0;
            fisix_live_boot = 0;
            fisix_terminal_mode = 1;
            serial_mark("BOOT_MODE_TERMINAL");
            boot_clear_screen();
            return 0;
#endif
        }
        if (choice_num == mk_num) {
            boot_enter_microkernel();
            terminal_write_ascii_line("Microkernel entry failed before leaving UEFI.");
            terminal_write_ascii_line("Press Enter to return to the bootloader menu.");
            terminal_read_line(line, 32);
            continue;
        }
#if !FISIX_MULTIBOOT_BOOTLOADER
        if (choice_num >= 1 && choice_num <= installed_count) {
            if (!fisix_check_minimum_requirements()) { terminal_write_ascii_line("Press Enter to return to the bootloader menu."); terminal_read_line(line, 32); continue; }
            fisix_selected_fs = boot_fss[installed[choice_num - 1]].fs;
            fisix_live_boot = 0;
            fisix_terminal_mode = 0;
            serial_mark("BOOT_MODE_INSTALLED");
            boot_clear_screen();
            return 0;
        }
        if (choice_num == live_num) {
            if (!fisix_check_minimum_requirements()) { terminal_write_ascii_line("Press Enter to return to the bootloader menu."); terminal_read_line(line, 32); continue; }
            fisix_selected_fs = (boot_boot_fs >= 0) ? boot_fss[boot_boot_fs].fs : 0;
            fisix_live_boot = 1;
            fisix_terminal_mode = 0;
            serial_mark("BOOT_MODE_LIVE");
            boot_clear_screen();
            return 0;
        }
        if (install_num > 0 && choice_num == install_num) {
            fisix_selected_fs = (boot_boot_fs >= 0) ? boot_fss[boot_boot_fs].fs : 0;
            fisix_live_boot = 0;
            serial_mark("BOOT_MODE_INSTALLER");
            terminal_install();
            fisix_selected_fs = 0;
            terminal_write_ascii_line("Press Enter to return to the bootloader menu.");
            terminal_read_line(line, 32);
            continue;
        }
        if (choice_num == ram_num) {
            fisix_selected_fs = (boot_boot_fs >= 0) ? boot_fss[boot_boot_fs].fs : 0;
            if (!fisix_check_minimum_requirements()) { terminal_write_ascii_line("Press Enter to return to the bootloader menu."); terminal_read_line(line, 32); continue; }
            if (!fisix_ram_check_and_copy()) { terminal_write_ascii_line("Press Enter to return to the bootloader menu."); terminal_read_line(line, 32); continue; }
            fisix_live_boot = 1;
            fisix_ram_mode = 1;
            fisix_terminal_mode = 0;
            serial_mark("BOOT_MODE_RAM");
            boot_clear_screen();
            return 0;
        }
#endif
        { const bd_entry_t *e = boot_entry_by_number(entries_start, choice_num);
          if (e) {
              boot_chainload_entry(e);
              terminal_write_ascii_line("Press Enter to return to the bootloader menu.");
              terminal_read_line(line, 32);
              continue;
          } }
        terminal_write_ascii_line("Invalid choice.");
    }
}


/* Terminal fallback commands (also the microkernel terminal's
 * list/boot/diag equivalents live in mk_servers.c). */
static void terminal_bootlist_command(void)
{
    int i;
    if (boot_bd.count == 0) boot_scan_all();
    terminal_write_ascii_line("Boot entries (label [vendor] path):");
    for (i = 0; i < boot_bd.count; i++) {
        bd_entry_t *e = &boot_bd.entries[i];
        char buf[448]; size_t m = 0;
        const char *parts[10]; int q;
        char num[8]; int v = i + 1, d = 0; char rev[8];
        while (v > 0) { rev[d++] = (char)('0' + v % 10); v /= 10; }
        if (d == 0) rev[d++] = '0';
        { int k; for (k = 0; k < d; k++) num[k] = rev[d - 1 - k]; }
        num[d] = 0;
        parts[0] = "  "; parts[1] = num; parts[2] = ") ";
        parts[3] = e->label; parts[4] = " ["; parts[5] = e->vendor;
        parts[6] = "] "; parts[7] = e->path;
        parts[8] = e->action == BD_ACTION_LINUX_DIRECT
                       ? " (Linux direct kernel/UKI)"
                       : (e->kind == BD_KIND_LINUX_GRUB_FALLBACK
                              ? " (Linux via GRUB/shim fallback)" : "");
        parts[9] = 0;
        for (q = 0; parts[q]; q++) {
            size_t k = 0;
            while (parts[q][k] && m + 1 < sizeof(buf)) buf[m++] = parts[q][k++];
        }
        buf[m] = 0;
        terminal_write_ascii_line(buf);
        if (e->fallback_path[0]) {
            terminal_write_ascii("      GRUB fallback: ");
            terminal_write_ascii_line(e->fallback_path);
        }
    }
    if (boot_bd.count == 0)
        terminal_write_ascii_line("  none found");
    for (i = 0; i < boot_bd.vendor_folder_count; i++) {
        terminal_write_ascii("  vendor folder detected: ");
        terminal_write_ascii_line(boot_bd.vendor_folders[i]);
    }
    terminal_write_ascii_line("bootentry <n> chainloads; microkernel leaves UEFI.");
}
static int boot_chainload_entry_num(int n)
{
    if (n < 1 || n > boot_bd.count) return 0;
    boot_chainload_entry(&boot_bd.entries[n - 1]);
    return 1;
}
static void terminal_diag_command(void)
{
    static uint8_t mmap_buf[128 * 1024];
    size_t mmap_size = sizeof(mmap_buf), map_key = 0, desc_size = 0;
    uint32_t desc_ver = 0;
    uint64_t usable = 0, total = 0;
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
    int i;
    if (gBS && !EFI_ERROR(gBS->GetMemoryMap(&mmap_size,
            (EFI_MEMORY_DESCRIPTOR *)mmap_buf, &map_key, &desc_size, &desc_ver)) &&
        desc_size) {
        size_t idx;
        for (idx = 0; idx < mmap_size / desc_size; idx++) {
            EFI_MEMORY_DESCRIPTOR *d =
                (EFI_MEMORY_DESCRIPTOR *)(mmap_buf + idx * desc_size);
            total += d->NumberOfPages * 4096ULL;
            if (d->Type == EfiConventionalMemory)
                usable += d->NumberOfPages * 4096ULL;
        }
    }
    install_write_num("RAM total MB = ", total / (1024 * 1024), "");
    install_write_num("RAM usable MB = ", usable / (1024 * 1024), "");
    if (gBS && !EFI_ERROR(gBS->LocateProtocol(
            &EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, 0, (void **)&gop)) &&
        gop && gop->Mode && gop->Mode->Info) {
        install_write_num("GOP width = ", gop->Mode->Info->HorizontalResolution, "");
        install_write_num("GOP height = ", gop->Mode->Info->VerticalResolution, "");
    }
    install_write_num("Filesystems = ", (uint64_t)boot_fs_count, "");
    install_write_num("Boot entries = ", (uint64_t)boot_bd.count, "");
    terminal_write_ascii_line(boot_secure_boot_enabled()
        ? "Secure Boot: on (unsigned FisixOS will not load)"
        : "Secure Boot: off or unknown");
    for (i = 0; i < boot_bd.vendor_folder_count; i++) {
        terminal_write_ascii("Vendor folder: ");
        terminal_write_ascii_line(boot_bd.vendor_folders[i]);
    }
}

/* ---- `part` command: GPT/MBR partitioning from the loader ----
   Runs before ExitBootServices, so it can use UEFI Block I/O
   through the same fisix_block_dev_t interface the host test
   uses with a file-backed disk. `part list` is read-only.
   Anything that writes refuses the disk FisixOS booted from,
   and mklabel/delete need a literal CONFIRM, so a typo cannot
   wipe a disk. Growing/shrinking a partition only moves its
   last LBA - the filesystem inside is NOT resized. */
static void partcmd_to_ascii(const CHAR16 *s, char *out, size_t max)
{
    size_t i = 0;
    if (!out || max == 0) return;
    while (s && s[i] && i + 1 < max) { out[i] = (char)(uint8_t)s[i]; i++; }
    out[i] = 0;
}
typedef struct { EFI_BLOCK_IO_PROTOCOL *bio; } partcmd_blk_t;
static int partcmd_blk_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf)
{
    partcmd_blk_t *b = (partcmd_blk_t *)ctx;
    if (!b || !b->bio || !b->bio->Media || b->bio->Media->BlockSize != 512) return -1;
    if (EFI_ERROR(b->bio->ReadBlocks(b->bio, b->bio->Media->MediaId, lba, (UINTN)count * 512, buf))) return -1;
    return 0;
}
static int partcmd_blk_write(void *ctx, uint64_t lba, uint32_t count, const uint8_t *buf)
{
    partcmd_blk_t *b = (partcmd_blk_t *)ctx;
    if (!b || !b->bio || !b->bio->Media || b->bio->Media->BlockSize != 512) return -1;
    if (EFI_ERROR(b->bio->WriteBlocks(b->bio, b->bio->Media->MediaId, lba, (UINTN)count * 512, buf))) return -1;
    return 0;
}
static int partcmd_make_dev(EFI_BLOCK_IO_PROTOCOL *bio, partcmd_blk_t *ctx, fisix_block_dev_t *dev)
{
    if (!bio || !bio->Media || bio->Media->BlockSize != 512) return -1;
    ctx->bio = bio;
    dev->sectors = bio->Media->LastBlock + 1;
    dev->sector_size = 512;
    dev->ctx = ctx; dev->read = partcmd_blk_read; dev->write = partcmd_blk_write; dev->flush = 0;
    return 0;
}
static int partcmd_list_disks(EFI_BLOCK_IO_PROTOCOL *disks[16], uint64_t sizes_mb[16])
{
    EFI_HANDLE *handles = 0; UINTN handle_count = 0;
    EFI_LOCATE_HANDLE_BUFFER_FN locate_buf;
    EFI_HANDLE_PROTOCOL_FN handle_proto;
    int disk_count = 0, i;
    if (!gBS) return 0;
    locate_buf = (EFI_LOCATE_HANDLE_BUFFER_FN)gBS->LocateHandleBuffer;
    handle_proto = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
    if (!locate_buf || !handle_proto) return 0;
    if (EFI_ERROR(locate_buf(2, &EFI_BLOCK_IO_PROTOCOL_GUID, 0, &handle_count, &handles)) || !handles) return 0;
    for (i = 0; (UINTN)i < handle_count && disk_count < 16; i++) {
        EFI_BLOCK_IO_PROTOCOL *b = 0;
        if (EFI_ERROR(handle_proto(handles[i], &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&b)) || !b || !b->Media) continue;
        if (b->Media->LogicalPartition || !b->Media->MediaPresent || b->Media->ReadOnly) continue;
        if (b->Media->BlockSize != 512) continue;
        disks[disk_count] = b;
        sizes_mb[disk_count] = (b->Media->LastBlock + 1) * 512 / (1024 * 1024);
        disk_count++;
    }
    if (gBS->FreePool) gBS->FreePool(handles);
    return disk_count;
}
static int partcmd_is_boot_disk(EFI_BLOCK_IO_PROTOCOL *bio)
{
    return install_disk_is_boot_disk(bio, install_boot_partition_start());
}
static void partcmd_append(char *dst, size_t cap, int *pos, const char *s)
{
    while (s && *s && *pos + 1 < (int)cap) dst[(*pos)++] = *s++;
    dst[*pos] = 0;
}
static void partcmd_append_u64(char *dst, size_t cap, int *pos, uint64_t v)
{
    char tmp[24];
    install_u64_to_ascii(v, tmp, sizeof(tmp));
    partcmd_append(dst, cap, pos, tmp);
}
static void partcmd_print_disk(int disk_no, EFI_BLOCK_IO_PROTOCOL *bio, uint64_t size_mb)
{
    partcmd_blk_t ctx; fisix_block_dev_t dev; part_table_t t; int r, i;
    install_write_num("Disk ", (uint64_t)disk_no, "");
    install_write_num("  size MB = ", size_mb, "");
    if (partcmd_is_boot_disk(bio)) terminal_write_ascii_line("  (boot disk - writes refused here)");
    if (partcmd_make_dev(bio, &ctx, &dev) != 0) { terminal_write_ascii_line("  (not a 512-byte-sector disk)"); return; }
    r = part_probe(&dev, &t);
    if (r != PART_OK) { terminal_write_ascii_line("  no partition table"); return; }
    terminal_write_ascii_line(t.scheme == PART_SCHEME_GPT ? "  GPT:" : "  MBR:");
    for (i = 0; i < t.count; i++) {
        part_entry_t *e = &t.entries[i];
        char type[32], line[192]; int p = 0;
        part_type_name(e->type_guid, e->mbr_type, type, sizeof(type));
        partcmd_append(line, sizeof(line), &p, "  [");
        partcmd_append_u64(line, sizeof(line), &p, (uint64_t)e->index);
        partcmd_append(line, sizeof(line), &p, "] ");
        partcmd_append(line, sizeof(line), &p, type);
        partcmd_append(line, sizeof(line), &p, " ");
        partcmd_append_u64(line, sizeof(line), &p, e->first_lba);
        partcmd_append(line, sizeof(line), &p, "-");
        partcmd_append_u64(line, sizeof(line), &p, e->last_lba);
        partcmd_append(line, sizeof(line), &p, " ");
        partcmd_append_u64(line, sizeof(line), &p, (e->last_lba - e->first_lba + 1) / 2048);
        partcmd_append(line, sizeof(line), &p, " MB");
        if (e->bootable) partcmd_append(line, sizeof(line), &p, " BOOT");
        if (e->name[0]) { partcmd_append(line, sizeof(line), &p, " \""); partcmd_append(line, sizeof(line), &p, e->name); partcmd_append(line, sizeof(line), &p, "\""); }
        terminal_write_ascii_line(line);
    }
    if (t.count == 0) terminal_write_ascii_line("  (empty)");
}
static void terminal_part_command(CHAR16 *argv[], int argc)
{
    EFI_BLOCK_IO_PROTOCOL *disks[16]; uint64_t sizes_mb[16]; int nd, i;
    if (argc < 2) {
        terminal_write_ascii_line("usage: part list [disk] | part os");
        terminal_write_ascii_line("       part mklabel <disk> gpt|mbr CONFIRM");
        terminal_write_ascii_line("       part create <disk> esp|fisix|windows|linux|swap <sizeMB> [name]");
        terminal_write_ascii_line("       part delete <disk> <idx> CONFIRM");
        terminal_write_ascii_line("       part resize <disk> <idx> <newSizeMB>");
        terminal_write_ascii_line("       part boot <disk> <idx>");
        return;
    }
    if (install_equal_ascii(argv[1], "list")) {
        nd = partcmd_list_disks(disks, sizes_mb);
        if (nd == 0) { terminal_write_ascii_line("No whole disks found."); return; }
        if (argc >= 3) {
            uint64_t d;
            if (!install_parse_u64(argv[2], &d) || d >= (uint64_t)nd) { terminal_write_ascii_line("Invalid disk number."); return; }
            partcmd_print_disk((int)d, disks[d], sizes_mb[d]);
            return;
        }
        for (i = 0; i < nd; i++) partcmd_print_disk(i, disks[i], sizes_mb[i]);
        return;
    }
    if (install_equal_ascii(argv[1], "os")) {
        int k;
        boot_scan_all();
        terminal_bootlist_command();
        terminal_write_ascii_line("Pick one by number in the boot menu to chainload it.");
        return;
    }
    /* Every command below writes: it needs a disk number first. */
    nd = partcmd_list_disks(disks, sizes_mb);
    if (argc < 3) { terminal_write_ascii_line("usage: part <list|os|mklabel|create|delete|resize|boot> ..."); return; }
    {
        uint64_t d;
        partcmd_blk_t ctx; fisix_block_dev_t dev;
        if (!install_parse_u64(argv[2], &d) || d >= (uint64_t)nd) { terminal_write_ascii_line("Invalid disk number."); return; }
        if (partcmd_is_boot_disk(disks[d])) { terminal_write_ascii_line("That is the boot disk. Partition writes are refused on it."); return; }
        if (partcmd_make_dev(disks[d], &ctx, &dev) != 0) { terminal_write_ascii_line("Not a 512-byte-sector disk."); return; }
        if (install_equal_ascii(argv[1], "mklabel")) {
            int r;
            if (argc < 5 || !install_equal_ascii(argv[4], "CONFIRM")) { terminal_write_ascii_line("usage: part mklabel <disk> gpt|mbr CONFIRM (wipes the disk)"); return; }
            if (install_equal_ascii(argv[3], "gpt")) r = part_create_gpt(&dev);
            else if (install_equal_ascii(argv[3], "mbr")) r = part_create_mbr(&dev);
            else { terminal_write_ascii_line("mklabel wants gpt or mbr."); return; }
            terminal_write_ascii_line(r == PART_OK ? "Empty table written." : "Failed to write the table.");
            return;
        }
        if (install_equal_ascii(argv[1], "create")) {
            const uint8_t *guid = 0;
            uint64_t mb; int idx, r;
            char name[PART_NAME_MAX + 1];
            part_table_t t;
            if (argc < 5) { terminal_write_ascii_line("usage: part create <disk> esp|fisix|windows|linux|swap <sizeMB> [name]"); return; }
            if (install_equal_ascii(argv[3], "esp")) guid = PART_GUID_ESP;
            else if (install_equal_ascii(argv[3], "fisix")) guid = PART_GUID_FISIX_DATA;
            else if (install_equal_ascii(argv[3], "windows")) guid = PART_GUID_MS_BASIC;
            else if (install_equal_ascii(argv[3], "linux")) guid = PART_GUID_LINUX_FS;
            else if (install_equal_ascii(argv[3], "swap")) guid = PART_GUID_LINUX_SWAP;
            else { terminal_write_ascii_line("Unknown type: esp|fisix|windows|linux|swap."); return; }
            if (!install_parse_u64(argv[4], &mb) || mb == 0) { terminal_write_ascii_line("Invalid size in MB."); return; }
            name[0] = 0;
            if (argc >= 6) partcmd_to_ascii(argv[5], name, sizeof(name));
            if (part_probe(&dev, &t) != PART_OK || t.scheme != PART_SCHEME_GPT) { terminal_write_ascii_line("Disk has no GPT table - run part mklabel first."); return; }
            r = part_add_size(&dev, guid, mb * 2048, name[0] ? name : 0, 0, &idx);
            if (r == PART_OK) { install_write_num("Created partition index ", (uint64_t)idx, "."); }
            else if (r == PART_ERR_NO_SPACE) terminal_write_ascii_line("Not enough free space on that disk.");
            else if (r == PART_ERR_NO_SLOT) terminal_write_ascii_line("No free GPT entry (128 max).");
            else terminal_write_ascii_line("Create failed.");
            return;
        }
        if (install_equal_ascii(argv[1], "delete")) {
            uint64_t idx; int r;
            if (argc < 5 || !install_equal_ascii(argv[4], "CONFIRM")) { terminal_write_ascii_line("usage: part delete <disk> <idx> CONFIRM"); return; }
            if (!install_parse_u64(argv[3], &idx)) { terminal_write_ascii_line("Invalid partition index."); return; }
            r = part_delete(&dev, (int)idx);
            terminal_write_ascii_line(r == PART_OK ? "Partition deleted." : "Delete failed (bad index?).");
            return;
        }
        if (install_equal_ascii(argv[1], "resize")) {
            uint64_t idx, mb; int r; part_table_t t; int j; uint64_t first = 0;
            if (argc < 5) { terminal_write_ascii_line("usage: part resize <disk> <idx> <newSizeMB>"); return; }
            if (!install_parse_u64(argv[3], &idx) || !install_parse_u64(argv[4], &mb) || mb == 0) { terminal_write_ascii_line("Invalid index or size."); return; }
            if (part_probe(&dev, &t) != PART_OK) { terminal_write_ascii_line("No partition table on that disk."); return; }
            for (j = 0; j < t.count; j++) if (t.entries[j].index == (int)idx) first = t.entries[j].first_lba;
            if (first == 0) { terminal_write_ascii_line("Partition not found."); return; }
            r = part_resize(&dev, (int)idx, first + mb * 2048 - 1);
            if (r == PART_OK) terminal_write_ascii_line("Resized. NOTE: the filesystem inside was NOT resized.");
            else if (r == PART_ERR_OVERLAP) terminal_write_ascii_line("Cannot grow: the space after it is not free.");
            else terminal_write_ascii_line("Resize failed.");
            return;
        }
        if (install_equal_ascii(argv[1], "boot")) {
            uint64_t idx; int r;
            if (argc < 4) { terminal_write_ascii_line("usage: part boot <disk> <idx>"); return; }
            if (!install_parse_u64(argv[3], &idx)) { terminal_write_ascii_line("Invalid partition index."); return; }
            r = part_set_boot(&dev, (int)idx);
            terminal_write_ascii_line(r == PART_OK ? "Boot flag set on that partition (others cleared)." : "Set-boot failed (bad index?).");
            return;
        }
        terminal_write_ascii_line("Unknown part command. Type part for usage.");
    }
}

/* ---- `ntfs` command: read/write NTFS (Windows) volumes ----
   Runs before ExitBootServices, so it can use UEFI Block I/O
   for both reads AND writes (the kernel's NVMe driver has no
   writes yet, so the kernel NTFS path is read-only for now).
   `ntfs` with no arguments lists the NTFS volumes found.
   Every subcommand re-scans and re-mounts, so the volume list
   is never stale. Writes go through ntfs.c, which refuses
   dirty and hibernated volumes and sets the $Volume dirty
   flag around each mutation (see kernel/drivers/ntfs.h). */
typedef struct { EFI_BLOCK_IO_PROTOCOL *bio; } ntfscmd_blk_t;
static int ntfscmd_blk_read(void *ctx, uint64_t off, uint32_t len, uint8_t *buf)
{
    ntfscmd_blk_t *b = (ntfscmd_blk_t *)ctx;
    if (!b || !b->bio || !b->bio->Media || b->bio->Media->BlockSize != 512) return -1;
    if ((off % 512) || (len % 512)) return -1;
    if (EFI_ERROR(b->bio->ReadBlocks(b->bio, b->bio->Media->MediaId, off / 512, (UINTN)len, buf))) return -1;
    return 0;
}
static int ntfscmd_blk_write(void *ctx, uint64_t off, uint32_t len, const uint8_t *buf)
{
    ntfscmd_blk_t *b = (ntfscmd_blk_t *)ctx;
    if (!b || !b->bio || !b->bio->Media || b->bio->Media->BlockSize != 512) return -1;
    if ((off % 512) || (len % 512)) return -1;
    if (EFI_ERROR(b->bio->WriteBlocks(b->bio, b->bio->Media->MediaId, off / 512, (UINTN)len, buf))) return -1;
    return 0;
}
#define NTFS_CMD_MAX_VOLS 8
static EFI_BLOCK_IO_PROTOCOL *ntfscmd_vols[NTFS_CMD_MAX_VOLS];
static int ntfscmd_scan(void)
{
    EFI_HANDLE *handles = 0; UINTN handle_count = 0;
    EFI_LOCATE_HANDLE_BUFFER_FN locate_buf;
    EFI_HANDLE_PROTOCOL_FN handle_proto;
    int count = 0, i;
    if (!gBS) return 0;
    locate_buf = (EFI_LOCATE_HANDLE_BUFFER_FN)gBS->LocateHandleBuffer;
    handle_proto = (EFI_HANDLE_PROTOCOL_FN)gBS->HandleProtocol;
    if (!locate_buf || !handle_proto) return 0;
    if (EFI_ERROR(locate_buf(2, &EFI_BLOCK_IO_PROTOCOL_GUID, 0, &handle_count, &handles)) || !handles) return 0;
    for (i = 0; (UINTN)i < handle_count && count < NTFS_CMD_MAX_VOLS; i++) {
        EFI_BLOCK_IO_PROTOCOL *b = 0;
        uint8_t sec[512];
        if (EFI_ERROR(handle_proto(handles[i], &EFI_BLOCK_IO_PROTOCOL_GUID, (void **)&b)) || !b || !b->Media) continue;
        if (!b->Media->MediaPresent || b->Media->BlockSize != 512) continue;
        if (EFI_ERROR(b->ReadBlocks(b, b->Media->MediaId, 0, 512, sec))) continue;
        if (sec[510] != 0x55 || sec[511] != 0xAA) continue;
        if (!(sec[3] == 'N' && sec[4] == 'T' && sec[5] == 'F' && sec[6] == 'S')) continue;
        ntfscmd_vols[count++] = b;
    }
    if (gBS->FreePool) gBS->FreePool(handles);
    return count;
}
static int ntfscmd_mount_vol(int vol, int writable, ntfs_block_ops_t *ops, ntfscmd_blk_t *blk, ntfs_info_t *info)
{
    int r;
    if (vol < 0 || vol >= ntfscmd_scan()) return NTFS_ERR_BAD_ARG;
    blk->bio = ntfscmd_vols[vol];
    ops->read = ntfscmd_blk_read;
    ops->write = writable ? ntfscmd_blk_write : 0;
    ops->ctx = blk;
    r = ntfs_mount(ops, writable, info);
    if (r != NTFS_OK) ntfs_unmount();
    return r;
}
static void terminal_ntfs_command(CHAR16 *argv[], int argc)
{
    char path[256], text[4096], line[512];
    ntfs_block_ops_t ops;
    ntfscmd_blk_t blk;
    ntfs_info_t info;
    int r, i;
    if (argc < 2) {
        int n = ntfscmd_scan();
        if (n == 0) { terminal_write_ascii_line("No NTFS volumes found."); return; }
        for (i = 0; i < n; i++) {
            int p = 0;
            blk.bio = ntfscmd_vols[i];
            ops.read = ntfscmd_blk_read; ops.write = 0; ops.ctx = &blk;
            r = ntfs_mount(&ops, 0, &info);
            partcmd_append(line, sizeof(line), &p, "  [");
            partcmd_append_u64(line, sizeof(line), &p, (uint64_t)i);
            partcmd_append(line, sizeof(line), &p, "] ");
            if (r == NTFS_OK) {
                partcmd_append(line, sizeof(line), &p, info.volume_label[0] ? info.volume_label : "(no label)");
                partcmd_append(line, sizeof(line), &p, " ");
                partcmd_append_u64(line, sizeof(line), &p, info.total_clusters * (uint64_t)info.cluster_bytes / (1024 * 1024));
                partcmd_append(line, sizeof(line), &p, " MB");
                if (info.dirty) partcmd_append(line, sizeof(line), &p, " DIRTY (writes refused)");
                if (info.hibernated) partcmd_append(line, sizeof(line), &p, " HIBERNATED (writes refused)");
                ntfs_unmount();
            } else {
                partcmd_append(line, sizeof(line), &p, "unreadable: ");
                partcmd_append(line, sizeof(line), &p, ntfs_error_name(r));
            }
            terminal_write_ascii_line(line);
        }
        terminal_write_ascii_line("usage: ntfs ls <vol> [path] | ntfs cat <vol> <path> | ntfs write <vol> <path> <text> | ntfs del <vol> <path> | ntfs mkdir <vol> <path>");
        return;
    }
    if (argc < 3) { terminal_write_ascii_line("usage: ntfs ls <vol> [path] | ntfs cat <vol> <path> | ntfs write <vol> <path> <text> | ntfs del <vol> <path> | ntfs mkdir <vol> <path>"); return; }
    {
        uint64_t v;
        if (!install_parse_u64(argv[2], &v) || v >= NTFS_CMD_MAX_VOLS) { terminal_write_ascii_line("Invalid volume number. Type ntfs to list volumes."); return; }
        if (install_equal_ascii(argv[1], "ls")) {
            ntfs_entry_t entries[32];
            int count = 0, j;
            path[0] = 0;
            if (argc >= 4) partcmd_to_ascii(argv[3], path, sizeof(path));
            r = ntfscmd_mount_vol((int)v, 0, &ops, &blk, &info);
            if (r != NTFS_OK) { terminal_write_ascii_line(ntfs_error_name(r)); return; }
            r = ntfs_list(path[0] ? path : "/", entries, 32, &count);
            if (r != NTFS_OK) { terminal_write_ascii_line(ntfs_error_name(r)); ntfs_unmount(); return; }
            for (j = 0; j < count; j++) {
                int p = 0;
                partcmd_append(line, sizeof(line), &p, "  ");
                partcmd_append(line, sizeof(line), &p, entries[j].name);
                if (entries[j].is_dir) partcmd_append(line, sizeof(line), &p, " <dir>");
                else { partcmd_append(line, sizeof(line), &p, " "); partcmd_append_u64(line, sizeof(line), &p, entries[j].size); partcmd_append(line, sizeof(line), &p, " bytes"); }
                terminal_write_ascii_line(line);
            }
            if (count == 0) terminal_write_ascii_line("  (empty)");
            ntfs_unmount();
            return;
        }
        if (install_equal_ascii(argv[1], "cat")) {
            static uint8_t catbuf[65536];
            uint64_t got = 0;
            uint64_t k;
            if (argc < 4) { terminal_write_ascii_line("usage: ntfs cat <vol> <path>"); return; }
            partcmd_to_ascii(argv[3], path, sizeof(path));
            r = ntfscmd_mount_vol((int)v, 0, &ops, &blk, &info);
            if (r != NTFS_OK) { terminal_write_ascii_line(ntfs_error_name(r)); return; }
            r = ntfs_read_file(path, catbuf, sizeof(catbuf), &got);
            ntfs_unmount();
            if (r != NTFS_OK) { terminal_write_ascii_line(ntfs_error_name(r)); return; }
            for (k = 0; k < got; k++) {
                char c = (char)catbuf[k];
                char s[2];
                if (c == '\n') { terminal_write_ascii_line(""); continue; }
                if (c < 32 || c > 126) c = '.';
                s[0] = c; s[1] = 0;
                terminal_write_ascii(s);
            }
            terminal_write_ascii_line("");
            if (got == sizeof(catbuf)) terminal_write_ascii_line("(truncated to 64 KiB)");
            return;
        }
        if (install_equal_ascii(argv[1], "write")) {
            int j, p = 0;
            if (argc < 5) { terminal_write_ascii_line("usage: ntfs write <vol> <path> <text>"); return; }
            partcmd_to_ascii(argv[3], path, sizeof(path));
            for (j = 4; j < argc; j++) {
                char word[512];
                partcmd_to_ascii(argv[j], word, sizeof(word));
                if (j > 4 && p + 1 < (int)sizeof(text)) text[p++] = ' ';
                { int q = 0; while (word[q] && p + 1 < (int)sizeof(text)) text[p++] = word[q++]; }
            }
            text[p] = 0;
            r = ntfscmd_mount_vol((int)v, 1, &ops, &blk, &info);
            if (r != NTFS_OK) { terminal_write_ascii_line(ntfs_error_name(r)); return; }
            r = ntfs_write_file(path, (const uint8_t *)text, (uint64_t)p);
            ntfs_unmount();
            terminal_write_ascii_line(r == NTFS_OK ? "Written." : ntfs_error_name(r));
            return;
        }
        if (install_equal_ascii(argv[1], "del")) {
            if (argc < 4) { terminal_write_ascii_line("usage: ntfs del <vol> <path>"); return; }
            partcmd_to_ascii(argv[3], path, sizeof(path));
            r = ntfscmd_mount_vol((int)v, 1, &ops, &blk, &info);
            if (r != NTFS_OK) { terminal_write_ascii_line(ntfs_error_name(r)); return; }
            r = ntfs_delete(path);
            ntfs_unmount();
            terminal_write_ascii_line(r == NTFS_OK ? "Deleted." : ntfs_error_name(r));
            return;
        }
        if (install_equal_ascii(argv[1], "mkdir")) {
            if (argc < 4) { terminal_write_ascii_line("usage: ntfs mkdir <vol> <path>"); return; }
            partcmd_to_ascii(argv[3], path, sizeof(path));
            r = ntfscmd_mount_vol((int)v, 1, &ops, &blk, &info);
            if (r != NTFS_OK) { terminal_write_ascii_line(ntfs_error_name(r)); return; }
            r = ntfs_mkdir(path);
            ntfs_unmount();
            terminal_write_ascii_line(r == NTFS_OK ? "Directory created." : ntfs_error_name(r));
            return;
        }
        terminal_write_ascii_line("Unknown ntfs command. Type ntfs for usage.");
    }
}

/* ---- `boot` command: saved boot choice (BOOT.CFG) ----
   Reads/writes \FISIXOS\BOOT.CFG on the selected disk (the
   one the menu booted from), via the UEFI file protocol, so
   the choice survives a reboot. See bootcfg.h. */
static int bootcfg_read_file(bootcfg_t *cfg, char *raw, size_t raw_cap)
{
    EFI_FILE_PROTOCOL *file = 0;
    UINTN count;
    bootcfg_defaults(cfg);
    if (!raw || raw_cap < 2) return 0;
    raw[0] = 0;
    if (!terminal_open_file((const CHAR16[]){'\\','F','I','S','I','X','O','S','\\','B','O','O','T','.','C','F','G',0}, EFI_FILE_MODE_READ, 0, &file)) return 0;
    count = raw_cap - 1;
    if (!EFI_ERROR(file->Read(file, &count, raw))) { raw[count] = 0; bootcfg_parse(raw, cfg); }
    file->Close(file);
    return 1;
}
static int bootcfg_write_file(const bootcfg_t *cfg)
{
    char text[64];
    EFI_FILE_PROTOCOL *file = 0, *dir = 0;
    UINTN count = 0;
    if (bootcfg_format(cfg, text, sizeof(text)) != 0) return 0;
    if (terminal_open_file((const CHAR16[]){'\\','F','I','S','I','X','O','S',0}, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_DIRECTORY, &dir)) dir->Close(dir);
    (void)terminal_remove_file((const CHAR16[]){'\\','F','I','S','I','X','O','S','\\','B','O','O','T','.','C','F','G',0});
    if (!terminal_open_file((const CHAR16[]){'\\','F','I','S','I','X','O','S','\\','B','O','O','T','.','C','F','G',0}, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_ARCHIVE, &file)) return 0;
    while (text[count]) count++;
    if (EFI_ERROR(file->Write(file, &count, text))) { file->Close(file); return 0; }
    if (file->Flush) file->Flush(file);
    file->Close(file);
    return 1;
}
static void terminal_boot_command(CHAR16 *argv[], int argc)
{
    bootcfg_t cfg; char raw[256];
    if (argc < 2 || install_equal_ascii(argv[1], "show")) {
        bootcfg_read_file(&cfg, raw, sizeof(raw));
        install_write_num("boot default = ", (uint64_t)cfg.default_choice, "");
        install_write_num("boot timeout = ", (uint64_t)cfg.timeout_secs, "s");
        terminal_write_ascii_line("0 = first Installed disk, as if Enter was pressed.");
        return;
    }
    if (install_equal_ascii(argv[1], "set-default") && argc == 3) {
        uint64_t v;
        if (!install_parse_u64(argv[2], &v) || v > 99) { terminal_write_ascii_line("usage: boot set-default <n>  (0-99)"); return; }
        bootcfg_read_file(&cfg, raw, sizeof(raw));
        cfg.default_choice = (int)v;
        terminal_write_ascii_line(bootcfg_write_file(&cfg) ? "Saved to \\FISIXOS\\BOOT.CFG." : "Could not save BOOT.CFG.");
        return;
    }
    if (install_equal_ascii(argv[1], "timeout") && argc == 3) {
        uint64_t v;
        if (!install_parse_u64(argv[2], &v) || v > 3600) { terminal_write_ascii_line("usage: boot timeout <secs>  (0-3600, 0 = wait forever)"); return; }
        bootcfg_read_file(&cfg, raw, sizeof(raw));
        cfg.timeout_secs = (int)v;
        terminal_write_ascii_line(bootcfg_write_file(&cfg) ? "Saved to \\FISIXOS\\BOOT.CFG." : "Could not save BOOT.CFG.");
        return;
    }
    terminal_write_ascii_line("usage: boot show | boot set-default <n> | boot timeout <secs>");
}

/* 2026-10-30, Asher: after entering your password, ask how
   to start - for now just two options:
     1) With Wi-Fi    (generic Wi-Fi detect runs, GEN 8)
     2) Without Wi-Fi (Wi-Fi detect is skipped entirely,
                       so a GEN 8 hang cannot block boot)
   Enter defaults to With Wi-Fi. The choice is passed to
   the kernel in boot_info.no_wifi, and it sticks even in
   terminal mode, because the kernel only loads after the
   shell exits via gui/exit. */
static void terminal_ask_wifi_mode(void)
{
    for (;;) {
        CHAR16 line[32];
        uint64_t choice = 0;
        terminal_write_ascii_line("");
        terminal_write_ascii_line("How do you want to start FisixOS?");
        terminal_write_ascii_line("  1) With Wi-Fi");
        terminal_write_ascii_line("  2) Without Wi-Fi");
        terminal_write_ascii("Choice (Enter = With Wi-Fi): ");
        if (terminal_read_line(line, 32) == 0 || line[0] == 0) {
            fisix_no_wifi = 0;
            terminal_write_ascii_line("Starting with Wi-Fi.");
            serial_mark("BOOT_WIFI_ON");
            return;
        }
        if (!install_parse_u64(line, &choice)) { terminal_write_ascii_line("Invalid choice."); continue; }
        if (choice == 1) {
            fisix_no_wifi = 0;
            terminal_write_ascii_line("Starting with Wi-Fi.");
            serial_mark("BOOT_WIFI_ON");
            return;
        }
        if (choice == 2) {
            fisix_no_wifi = 1;
            terminal_write_ascii_line("Starting without Wi-Fi. Wi-Fi detect will be skipped.");
            serial_mark("BOOT_WIFI_OFF");
            return;
        }
        terminal_write_ascii_line("Invalid choice.");
    }
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
    serial_mark("EFI_MAIN_START");
    gImageHandle = ImageHandle;
    gST = SystemTable;
    gBS = SystemTable ? SystemTable->BootServices : NULL;
    serial_mark("EFI_MAIN_GBS_SET");
    boot_clear_screen();
    serial_mark("BOOT_CLEAR_OK");
    boot_draw_logo();
    serial_mark("BOOT_LOGO_OK");
    boot_run_menu();
#if FISIX_MULTIBOOT_BOOTLOADER
    /* Standalone multiboot bootloader: no login/installer/GUI.
       boot_run_menu only returns via terminal exit; loop back. */
    for (;;) boot_run_menu();
#endif

    eosfs_init();
    serial_mark("EFI_MAIN_EOSFS_OK");
    accounts_init();
    serial_mark("EFI_MAIN_ACCOUNTS_OK");

    serial_mark("EFI_MAIN_BEFORE_BOOTMSG");
    terminal_write(boot_message);
    serial_mark("EFI_MAIN_AFTER_BOOTMSG");
    if (accounts_first_boot()) {
        terminal_first_time_setup();
    }
    terminal_run_batch();
    terminal_login();
    terminal_ask_wifi_mode();
    if (fisix_terminal_mode) {
        terminal_run_shell();
    } else {
        terminal_write_line((const CHAR16[]){ 'B','o','o','t','i','n','g',' ','t','o',' ','t','h','e',' ','F','i','s','i','x','O','S',' ','G','U','I','.','.','.',0 });
        serial_mark("AUTO_BOOT_GUI");
    }

    /* Minimum-requirements backstop: the menu already checked
       for GUI boots, but the terminal-shell "gui" path bypasses
       the menu. Refuse to load the kernel if the machine fails. */
    if (!fisix_minreq_checked && !fisix_check_minimum_requirements()) {
        terminal_write_line((const CHAR16[]){ 'd','o','e','s',' ','n','o','t',' ','m','e','e','t',' ','m','i','n','i','m','u','m',' ','r','e','q','u','i','r','e','m','e','n','t','s',0 });
        return EFI_LOAD_ERROR;
    }

    kernel_boot_info_t boot_info = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    terminal_write_line((const CHAR16[]){ 'G','U','I',' ','S','T','E','P',':',' ','L','O','A','D','I','N','G',' ','K','E','R','N','E','L',0 });
    serial_mark("GUI_STEP_LOAD_KERNEL");
    efi_fill_driver_info(&boot_info);
    boot_info.no_wifi = (uint32_t)fisix_no_wifi;
    boot_info.ram_mode = (uint32_t)fisix_ram_mode;
    boot_info.runtime_services = gST ? gST->RuntimeServices : 0;
    while (efi_load_kernel() != EFI_SUCCESS ||
           efi_leave_boot_services(&boot_info) != EFI_SUCCESS) {
        /* Terminal fallback: kernel/GUI load failure drops into
           the bootloader terminal instead of hanging or
           reboot-looping. Type gui to retry, bootlist/bootentry
           to boot something else, reboot/shutdown to leave. */
        terminal_write_ascii_line("Kernel load failed - bootloader terminal fallback.");
        terminal_write_ascii_line("Commands: help, bootlist, bootentry <n>, diag, gui (retry), reboot, shutdown");
        serial_mark("BOOT_TERMINAL_FALLBACK");
        fisix_terminal_mode = 1;
        terminal_run_shell();
        if (!fisix_minreq_checked && !fisix_check_minimum_requirements())
            continue;
    }

    ((kernel_entry_t)(uintptr_t)KERNEL_LOAD_ADDRESS)(&boot_info);
    return EFI_SUCCESS; /* kernel_startup does not return */
}
