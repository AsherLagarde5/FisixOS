/*
 * FisixOS BOOTNEXT.JSON: one-shot "boot this next" handoff.
 *
 * Why this exists: the bootloader microkernel runs after
 * ExitBootServices, but external operating systems (Windows Boot
 * Manager, Linux UKI/EFISTUB images, Haiku, LiberNT, OpenCore) expect
 * UEFI boot services and can only be started with LoadImage/StartImage
 * from the thin UEFI stage (Stage A).  So when the user picks an
 * external OS in the microkernel menu/terminal, the microkernel writes
 * \FISIXOS\BOOTNEXT.JSON on the boot ESP (through its storage server,
 * flushed and read-back verified), warm-resets, and Stage A on the next
 * boot processes the file with bn_process() before showing any menu.
 *
 * Delete-before-boot is mandatory and exactly in this order:
 *   read -> parse/validate -> DELETE the file -> verify it is gone ->
 *   only then boot what it named.
 * A failing entry therefore can never reboot-loop: the file is already
 * gone when the boot is attempted, and failure returns to the menu.
 * If deletion (or its verification) fails, the entry is NOT booted.
 * An invalid or oversized file is deleted and reported, never guessed.
 * The mechanism is one-shot: with no file present, bn_process()
 * returns BN_NONE and the caller shows the normal menu.
 *
 * Schema v1 (strict; unknown keys, duplicate keys, trailing garbage,
 * oversized fields and malformed escapes are all rejected):
 *
 *   {"version":1,
 *    "action":"chainload" | "linux-direct",
 *    "label":"Windows Boot Manager",
 *    "vendor":"Microsoft",
 *    "esp_guid":"<partition/filesystem GUID if known, else empty>",
 *    "volume_label":"<if known, else empty>",
 *    "loader":"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
 *    "cmdline":"<verbatim Linux options, else empty>",
 *    "initrd":["\\absolute\\esp\\paths"]}
 *
 * Paths use EFI backslashes, JSON-escaped in the file.  The whole file
 * is capped at BN_MAX_JSON bytes; the parser is a bounded hand-written
 * parser, not a general JSON library.
 *
 * Freestanding: only <stddef.h> is used; no allocation, no libc string
 * functions.  File access and booting are caller callbacks, so the
 * same state machine runs in Stage A (UEFI SimpleFileSystem) and in
 * host tests (mock filesystem).
 */
#ifndef FISIX_BOOT_BOOTNEXT_H
#define FISIX_BOOT_BOOTNEXT_H

#include <stddef.h>

#define BN_MAX_JSON 4096
#define BN_LABEL_MAX 96
#define BN_VENDOR_MAX 64
#define BN_PATH_MAX 256
#define BN_CMDLINE_MAX 512
#define BN_MAX_INITRD 4
#define BN_GUID_MAX 64

/* bootnext_t.action values. */
#define BN_ACTION_CHAINLOAD 0
#define BN_ACTION_LINUX_DIRECT 1

/* bn_serialize()/bn_parse() results. */
#define BN_OK 0
#define BN_EINVAL (-1)
#define BN_ENOSPC (-2)
#define BN_EPARSE (-3)

typedef struct {
    int version; /* must be 1 */
    int action;  /* BN_ACTION_CHAINLOAD or BN_ACTION_LINUX_DIRECT */
    char label[BN_LABEL_MAX];
    char vendor[BN_VENDOR_MAX];
    char esp_guid[BN_GUID_MAX];
    char volume_label[BN_VENDOR_MAX];
    char loader[BN_PATH_MAX]; /* absolute EFI path, starts with '\\' */
    char cmdline[BN_CMDLINE_MAX];
    char initrd[BN_MAX_INITRD][BN_PATH_MAX];
    int initrd_count;
} bootnext_t;

/*
 * Serialize a bootnext_t as strict schema-v1 JSON.  Validates first:
 * version must be 1, action must be known, loader and every initrd
 * path must start with a backslash, every string must be
 * NUL-terminated within its field and free of control characters.
 * On success *out_len (if non-NULL) is the JSON length excluding the
 * NUL terminator written at out[*out_len]; cap must leave room for
 * that terminator.  Returns BN_OK, BN_EINVAL or BN_ENOSPC.
 */
int bn_serialize(const bootnext_t *bn, char *out, size_t cap,
                 size_t *out_len);

/*
 * Parse schema-v1 JSON of the given length (not necessarily
 * NUL-terminated).  Rejects input over BN_MAX_JSON bytes, unknown
 * version (!= 1), unknown action, missing version/action/loader,
 * unknown or duplicate keys, malformed escapes, unescaped control
 * characters, oversized fields, paths not starting with a backslash,
 * and trailing garbage after the closing brace.  Optional string
 * fields default to empty; initrd defaults to none.  Returns BN_OK or
 * BN_EPARSE (BN_EINVAL for NULL arguments).
 */
int bn_parse(const char *json, size_t len, bootnext_t *out);

/*
 * Callbacks for bn_process().  All four must be provided.
 *
 * read_file: read \FISIXOS\BOOTNEXT.JSON into buf (capacity cap).
 *   Return 0 on success with *out_len set to the file's true size
 *   (copying at most cap bytes; if the true size exceeds cap, still
 *   report the true size so the oversized case is detected), 1 when
 *   the file does not exist, or a negative value on read error.
 * delete_file: delete the file.  Return 0 on success.
 * verify_deleted: return 0 only when the file is confirmed gone.
 * boot: attempt to boot the parsed entry (chainload, or Linux-direct
 *   with its cmdline/initrd).  Return 0 if the boot was started (in
 *   practice a successful chainload does not return), nonzero on
 *   failure.  Called only after the file is deleted and verified gone.
 */
typedef struct {
    int (*read_file)(void *ctx, char *buf, size_t cap, size_t *out_len);
    int (*delete_file)(void *ctx);
    int (*verify_deleted)(void *ctx);
    int (*boot)(void *ctx, const bootnext_t *bn);
} bn_ops_t;

enum bn_result {
    BN_NONE = 0,          /* no file: show the normal menu */
    BN_BOOTED = 1,        /* file deleted, boot callback succeeded */
    BN_INVALID_DELETED = 2, /* invalid/oversized file deleted, no boot */
    BN_DELETE_FAILED = 3, /* delete/verify failed: boot NOT attempted */
    BN_BOOT_FAILED = 4,   /* boot failed, file already gone: no loop */
    BN_READ_ERROR = 5     /* could not read the file: no delete/boot */
};

/*
 * Run the delete-before-boot state machine once.  out_parsed (if
 * non-NULL) receives the parsed entry when parsing succeeded and is
 * zeroed otherwise.  err (if non-NULL, capacity err_cap) receives a
 * short human-readable reason for non-BN_NONE/BN_BOOTED results, for
 * display on the menu.  Returns an enum bn_result value.
 */
int bn_process(void *ctx, const bn_ops_t *ops, bootnext_t *out_parsed,
               char *err, size_t err_cap);

#endif /* FISIX_BOOT_BOOTNEXT_H */
