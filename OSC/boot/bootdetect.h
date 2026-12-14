/*
 * bootdetect.h - pure EFI boot-entry classifier for FisixOS.
 *
 * The UEFI stage collects file paths from every SimpleFileSystem plus the
 * contents of small config files, feeds them in, and gets back labeled,
 * deduplicated boot entries. This module does no I/O, no allocation, and
 * no UEFI calls, so it is host-testable and freestanding-compatible
 * (stdint/stddef only).
 *
 * Paths may use backslashes or slashes and are matched case-insensitively;
 * the original capitalization is preserved for display and chainloading.
 * Normalized entry paths use backslashes and are absolute from the ESP
 * root, e.g. \EFI\Microsoft\Boot\bootmgfw.efi.
 *
 * For BD_ACTION_LINUX_DIRECT entries, cmdline holds the distro's options
 * verbatim from config evidence (never invented; empty if unknown) and
 * initrd[] holds absolute backslash ESP paths. The caller passes the
 * command line to the kernel EFI stub via LoadOptions, appending
 * "initrd=\absolute\esp\path" for each initrd[] entry.
 *
 * bd_result_t is large (pending candidates and config evidence live in
 * it); allocate it statically, not on a small stack.
 */
#ifndef FISIXOS_BOOTDETECT_H
#define FISIXOS_BOOTDETECT_H

#include <stddef.h>
#include <stdint.h>

#define BD_MAX_ENTRIES 96
#define BD_PATH_MAX 256
#define BD_LABEL_MAX 96
#define BD_VENDOR_MAX 64
#define BD_CMDLINE_MAX 512
#define BD_MAX_INITRD 4

/* Internal pending-state capacities (not part of the entry contract). */
#define BD_MAX_FILES 256
#define BD_MAX_CONFIG_ENTRIES 64
#define BD_MAX_SIGNATURES 32
#define BD_MAX_EXCLUDED 32
#define BD_MAX_VENDOR_FOLDERS 32

enum bd_kind {
    BD_KIND_UNKNOWN,
    BD_KIND_WINDOWS,
    BD_KIND_LINUX_DIRECT,
    BD_KIND_LINUX_GRUB_FALLBACK,
    BD_KIND_GRUB,
    BD_KIND_SYSTEMD_BOOT,
    BD_KIND_REFIND,
    BD_KIND_FISIXOS,
    BD_KIND_HAIKU,
    BD_KIND_ANDROID,
    BD_KIND_LIBERNT,
    BD_KIND_MACOS_OPENCORE,
    BD_KIND_MACOS,
    BD_KIND_FIRMWARE,
    BD_KIND_VENDOR_OS
};

enum bd_action {
    BD_ACTION_CHAINLOAD,
    BD_ACTION_LINUX_DIRECT
};

typedef struct {
    char label[BD_LABEL_MAX];
    char vendor[BD_VENDOR_MAX];       /* \EFI\<Vendor> folder, original case */
    char path[BD_PATH_MAX];           /* loader/kernel to start */
    char fallback_path[BD_PATH_MAX];  /* GRUB/shim fallback for direct entries */
    char cmdline[BD_CMDLINE_MAX];     /* verbatim Linux options, or empty */
    char initrd[BD_MAX_INITRD][BD_PATH_MAX];
    int initrd_count;
    int fs_index;                     /* caller-supplied filesystem index */
    int kind;                         /* enum bd_kind */
    int action;                       /* enum bd_action */
    int group;                        /* 0 = OS, 1 = firmware/diagnostics */
    int default_candidate;            /* 0 no, 1 OS entry, 2 BLS default */
} bd_entry_t;

/* A file path seen on one filesystem (candidate or evidence). */
typedef struct {
    int fs_index;
    char path[BD_PATH_MAX];
} bd_file_rec_t;

/* One parsed grub.cfg/android.cfg menuentry or BLS loader entry. */
typedef struct {
    int fs_index;
    int is_bls;                       /* 1 = \loader\entries\*.conf */
    int is_android;                   /* Android-x86 evidence present */
    char config_path[BD_PATH_MAX];
    char title[BD_LABEL_MAX];
    char android_label[BD_LABEL_MAX]; /* e.g. "Android-x86", "Bliss OS" */
    char kernel[BD_PATH_MAX];
    char efi_path[BD_PATH_MAX];       /* BLS "efi" key */
    char cmdline[BD_CMDLINE_MAX];
    char initrd[BD_MAX_INITRD][BD_PATH_MAX];
    int initrd_count;
} bd_config_rec_t;

/* Bounded content-signature hint for a bare BOOTX64/BOOTIA32 loader. */
typedef struct {
    int fs_index;
    int kind_hint;                    /* enum bd_kind, or BD_KIND_UNKNOWN */
    char path[BD_PATH_MAX];
} bd_signature_rec_t;

typedef struct {
    bd_entry_t entries[BD_MAX_ENTRIES];
    int count;
    /* Detected \EFI\<Vendor> folders, including ones with no .efi file
     * (e.g. Dell BIOS recovery), for terminal diagnostics. */
    char vendor_folders[BD_MAX_VENDOR_FOLDERS][BD_VENDOR_MAX];
    int vendor_folder_count;
    int secure_boot;

    /* Pending state filled by bd_add_* and consumed by bd_finalize. */
    bd_file_rec_t files[BD_MAX_FILES];
    int file_count;
    bd_config_rec_t configs[BD_MAX_CONFIG_ENTRIES];
    int config_count;
    bd_signature_rec_t signatures[BD_MAX_SIGNATURES];
    int signature_count;
    bd_file_rec_t excluded[BD_MAX_EXCLUDED];
    int excluded_count;
    char bls_default[BD_LABEL_MAX];   /* \loader\loader.conf "default" value */
} bd_result_t;

void bd_init(bd_result_t *r, int secure_boot);

/* Record any file path (backslash or slash). Records .efi candidates and
 * evidence files (android.cfg, config.plist, .rcv, kernels, initrds).
 * Returns 0 on success, negative on overflow or a bad path. */
int bd_add_file(bd_result_t *r, int fs_index, const char *path);

/* Record and parse a config file's text: grub.cfg/android.cfg
 * (menuentry titles, linux/linuxefi and initrd lines), BLS
 * \loader\entries\*.conf (title/linux/initrd/options/efi), or
 * \loader\loader.conf (default). Returns 0, negative on bad input. */
int bd_add_config(bd_result_t *r, int fs_index, const char *path,
                  const char *text);

/* Bounded content-signature check for a bare BOOTX64.EFI/BOOTIA32.EFI.
 * Only the first 256 KiB are scanned, for strong exact strings
 * (haiku_loader/Haiku, OpenCore, Android, GRUB). No match leaves the
 * loader unknown. Also records the file itself. */
int bd_add_signature(bd_result_t *r, int fs_index, const char *path,
                     const uint8_t *data, size_t len);

/* Drop an entry (e.g. the running bootloader itself) from the results. */
int bd_exclude_path(bd_result_t *r, int fs_index, const char *path);

/* Classify, deduplicate, and sort: OS group before firmware, BLS
 * default first, then kind priority, then label. default_candidate is
 * set only on OS entries. Safe to call again after adding more files. */
void bd_finalize(bd_result_t *r);

const char *bd_kind_name(int kind);

#endif /* FISIXOS_BOOTDETECT_H */
