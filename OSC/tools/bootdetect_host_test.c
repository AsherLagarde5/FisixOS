/*
 * bootdetect_host_test.c - host tests for the EFI boot-entry classifier.
 * Synthetic ESP trees only; no real multi-boot machine is involved.
 *
 * Build and run:
 *   gcc -std=c99 -Wall -Wextra -Werror \
 *       OSC/tools/bootdetect_host_test.c OSC/boot/bootdetect.c \
 *       -o /tmp/bootdetect_host_test && /tmp/bootdetect_host_test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../boot/bootdetect.h"

static bd_result_t R;
static int checks;
static int failures;

#define CHECK(cond, msg)                                                \
    do {                                                                \
        checks++;                                                       \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);        \
        }                                                               \
    } while (0)

static void reset(int secure_boot)
{
    bd_init(&R, secure_boot);
}

static void add(int fs, const char *path)
{
    CHECK(bd_add_file(&R, fs, path) == 0, "bd_add_file succeeds");
}

static const bd_entry_t *find_label(const char *label)
{
    int i;
    for (i = 0; i < R.count; i++) {
        if (strcmp(R.entries[i].label, label) == 0)
            return &R.entries[i];
    }
    return NULL;
}

static const bd_entry_t *find_label_contains(const char *needle)
{
    int i;
    for (i = 0; i < R.count; i++) {
        if (strstr(R.entries[i].label, needle) != NULL)
            return &R.entries[i];
    }
    return NULL;
}

static int count_kind(int kind)
{
    int i;
    int n = 0;
    for (i = 0; i < R.count; i++) {
        if (R.entries[i].kind == kind)
            n++;
    }
    return n;
}

static int has_vendor_folder(const char *vendor)
{
    int i;
    for (i = 0; i < R.vendor_folder_count; i++) {
        if (strcmp(R.vendor_folders[i], vendor) == 0)
            return 1;
    }
    return 0;
}

/* Linux direct boot: UKI chosen over GRUB, GRUB kept only as fallback. */
static void test_uki_over_grub(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\Linux\\ubuntu-6.8.efi");
    add(0, "\\EFI\\ubuntu\\shimx64.efi");
    add(0, "\\EFI\\ubuntu\\grubx64.efi");
    add(0, "\\EFI\\ubuntu\\mmx64.efi");
    bd_finalize(&R);
    CHECK(R.count == 1, "UKI suppresses separate Ubuntu GRUB entry");
    e = find_label_contains("ubuntu-6.8 (direct)");
    CHECK(e != NULL, "UKI labeled from filename stem + (direct)");
    if (e != NULL) {
        CHECK(e->kind == BD_KIND_LINUX_DIRECT, "UKI kind is linux-direct");
        CHECK(e->action == BD_ACTION_LINUX_DIRECT, "UKI action is direct");
        CHECK(strcmp(e->path, "\\EFI\\Linux\\ubuntu-6.8.efi") == 0,
              "UKI path preserved");
        CHECK(strstr(e->fallback_path, "grubx64.efi") != NULL,
              "GRUB recorded as fallback_path, not executed");
        CHECK(e->initrd_count == 0, "UKI bundles initrd, none paired");
    }
}

/* BLS Type #1 entry: title/linux/initrd/options, loader.conf default. */
static void test_bls(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\vmlinuz-6.9.1-fedora");
    add(0, "\\initramfs-6.9.1-fedora.img");
    add(0, "\\EFI\\systemd\\systemd-bootx64.efi");
    CHECK(bd_add_config(&R, 0, "\\loader\\entries\\fedora-6.9.conf",
                        "title Fedora Linux (6.9.1)\n"
                        "linux /vmlinuz-6.9.1-fedora\n"
                        "initrd /initramfs-6.9.1-fedora.img\n"
                        "options root=UUID=abc-123 ro quiet splash\n") == 0,
          "BLS entry config accepted");
    CHECK(bd_add_config(&R, 0, "\\loader\\loader.conf",
                        "timeout 5\ndefault fedora-*\n") == 0,
          "loader.conf accepted");
    bd_finalize(&R);
    e = find_label("Fedora Linux (6.9.1)");
    CHECK(e != NULL, "BLS title used as label");
    if (e != NULL) {
        CHECK(e->kind == BD_KIND_LINUX_DIRECT, "BLS entry is direct");
        CHECK(strcmp(e->path, "\\vmlinuz-6.9.1-fedora") == 0,
              "BLS kernel path");
        CHECK(e->initrd_count == 1, "BLS initrd count");
        CHECK(strcmp(e->initrd[0], "\\initramfs-6.9.1-fedora.img") == 0,
              "BLS initrd is absolute backslash ESP path");
        CHECK(strcmp(e->cmdline, "root=UUID=abc-123 ro quiet splash") == 0,
              "BLS options verbatim");
        CHECK(e->default_candidate == 2, "loader.conf default marked");
    }
    CHECK(find_label("systemd-boot") != NULL, "systemd-boot detected");
}

/* BLS efi key pointing at a UKI. */
static void test_bls_efi_uki(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\Linux\\arch-6.9.efi");
    CHECK(bd_add_config(&R, 0, "\\loader\\entries\\arch.conf",
                        "title Arch Linux\n"
                        "efi /EFI/Linux/arch-6.9.efi\n") == 0,
          "BLS efi config accepted");
    bd_finalize(&R);
    CHECK(R.count == 1, "BLS efi UKI not duplicated");
    e = find_label("Arch Linux");
    CHECK(e != NULL, "BLS efi title label");
    if (e != NULL)
        CHECK(e->action == BD_ACTION_LINUX_DIRECT, "BLS efi UKI is direct");
}

/* grub.cfg read to bypass GRUB when the kernel is on the ESP. */
static void test_grub_cfg_direct(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\ubuntu\\shimx64.efi");
    add(0, "\\EFI\\ubuntu\\grubx64.efi");
    add(0, "\\EFI\\ubuntu\\vmlinuz.efi");
    add(0, "\\EFI\\ubuntu\\initrd.img");
    CHECK(bd_add_config(&R, 0, "\\EFI\\ubuntu\\grub.cfg",
                        "menuentry 'Ubuntu' {\n"
                        "  linux /EFI/ubuntu/vmlinuz.efi "
                        "root=UUID=dead-beef ro quiet splash\n"
                        "  initrd /EFI/ubuntu/initrd.img\n"
                        "}\n") == 0,
          "grub.cfg accepted");
    bd_finalize(&R);
    CHECK(R.count == 1, "grub.cfg direct entry replaces GRUB entry");
    e = find_label("Ubuntu (direct)");
    CHECK(e != NULL, "grub.cfg entry labeled direct");
    if (e != NULL) {
        CHECK(e->action == BD_ACTION_LINUX_DIRECT, "kernel booted directly");
        CHECK(strcmp(e->path, "\\EFI\\ubuntu\\vmlinuz.efi") == 0,
              "kernel path from grub.cfg");
        CHECK(strcmp(e->cmdline, "root=UUID=dead-beef ro quiet splash") == 0,
              "grub.cfg cmdline verbatim, nothing invented");
        CHECK(e->initrd_count == 1 &&
                  strcmp(e->initrd[0], "\\EFI\\ubuntu\\initrd.img") == 0,
              "initrd reproduced as backslash ESP path");
        CHECK(strstr(e->fallback_path, "grubx64.efi") != NULL,
              "GRUB path kept only as fallback");
    }
}

/* Kernel only on unreachable ext4 /boot: labeled GRUB/shim fallback. */
static void test_grub_fallback_ext4(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\ubuntu\\shimx64.efi");
    add(0, "\\EFI\\ubuntu\\grubx64.efi");
    add(0, "\\EFI\\ubuntu\\mmx64.efi");
    add(0, "\\EFI\\ubuntu\\fbx64.efi");
    CHECK(bd_add_config(&R, 0, "\\EFI\\ubuntu\\grub.cfg",
                        "menuentry 'Ubuntu' {\n"
                        "  linux /boot/vmlinuz-6.8 root=UUID=x ro\n"
                        "  initrd /boot/initrd.img-6.8\n"
                        "}\n") == 0,
          "ext4 grub.cfg accepted");
    bd_finalize(&R);
    CHECK(R.count == 1, "ubuntu shim/grub/mm/fb deduped to one entry");
    e = find_label("Ubuntu (via GRUB/shim)");
    CHECK(e != NULL, "ext4-only kernel labeled via GRUB/shim");
    if (e != NULL) {
        CHECK(e->kind == BD_KIND_LINUX_GRUB_FALLBACK, "fallback kind");
        CHECK(e->action == BD_ACTION_CHAINLOAD, "fallback chainloads");
        CHECK(strstr(e->path, "grubx64.efi") != NULL,
              "non-Secure-Boot fallback prefers grubx64.efi");
        CHECK(e->cmdline[0] == '\0', "no direct cmdline claimed");
    }

    /* Secure Boot: the signed shim must be chainloaded instead. */
    reset(1);
    add(0, "\\EFI\\ubuntu\\shimx64.efi");
    add(0, "\\EFI\\ubuntu\\grubx64.efi");
    add(0, "\\EFI\\ubuntu\\mmx64.efi");
    bd_finalize(&R);
    CHECK(R.count == 1, "secure-boot ubuntu deduped to one entry");
    e = find_label("Ubuntu (via GRUB/shim)");
    CHECK(e != NULL, "secure-boot ubuntu fallback label");
    if (e != NULL)
        CHECK(strstr(e->path, "shimx64.efi") != NULL,
              "Secure Boot fallback chainloads shimx64.efi");
}

/* Pop!_OS and Arch EFISTUB layouts on the ESP. */
static void test_pop_and_arch_kernels(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\Pop_OS-1234abcd\\vmlinuz.efi");
    add(0, "\\EFI\\Pop_OS-1234abcd\\initrd.img");
    add(1, "\\vmlinuz-linux");
    add(1, "\\initramfs-linux.img");
    add(1, "\\intel-ucode.img");
    bd_finalize(&R);
    e = find_label("Pop!_OS (direct)");
    CHECK(e != NULL, "Pop_OS-<uuid> kernel labeled Pop!_OS (direct)");
    if (e != NULL) {
        CHECK(e->action == BD_ACTION_LINUX_DIRECT, "Pop kernel direct");
        CHECK(e->initrd_count == 1 &&
                  strcmp(e->initrd[0],
                         "\\EFI\\Pop_OS-1234abcd\\initrd.img") == 0,
              "Pop initrd paired from same directory");
        CHECK(e->cmdline[0] == '\0',
              "no cmdline invented without config evidence");
    }
    e = find_label("Arch Linux (direct)");
    CHECK(e != NULL, "root vmlinuz-linux labeled Arch Linux (direct)");
    if (e != NULL) {
        CHECK(e->initrd_count == 2, "Arch initramfs + microcode paired");
        CHECK(strstr(e->cmdline, "root=") == NULL,
              "no invented root= for standalone kernel");
    }
}

/* Vendor-folder naming: Microsoft, distro folders, uppercase, unknown. */
static void test_vendor_folders(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    add(0, "\\EFI\\Microsoft\\Boot\\winload.efi");
    add(0, "\\EFI\\Microsoft\\Boot\\cdboot.efi");
    add(0, "\\EFI\\debian\\grubx64.efi");
    add(0, "\\EFI\\fedora\\shimx64.efi");
    add(0, "\\EFI\\fedora\\grubx64.efi");
    add(0, "\\EFI\\arch\\grubx64.efi");
    add(0, "\\EFI\\FoobarOS\\loader.efi");
    add(0, "\\EFI\\freebsd\\loader.efi");
    bd_finalize(&R);
    e = find_label("Windows Boot Manager");
    CHECK(e != NULL, "Microsoft bootmgfw labeled Windows Boot Manager");
    if (e != NULL)
        CHECK(e->kind == BD_KIND_WINDOWS, "Windows kind");
    CHECK(count_kind(BD_KIND_WINDOWS) == 1,
          "winload/cdboot companions are not separate entries");
    CHECK(find_label("Debian (via GRUB/shim)") != NULL, "debian folder");
    CHECK(find_label("Fedora (via GRUB/shim)") != NULL, "fedora folder");
    CHECK(find_label("Arch Linux (via GRUB/shim)") != NULL, "arch folder");
    e = find_label("FoobarOS");
    CHECK(e != NULL, "unknown vendor folder labeled by folder name");
    if (e != NULL) {
        CHECK(e->kind == BD_KIND_VENDOR_OS, "FoobarOS kind vendor-os");
        CHECK(strcmp(e->vendor, "FoobarOS") == 0,
              "vendor capitalization preserved");
        CHECK(strcmp(e->path, "\\EFI\\FoobarOS\\loader.efi") == 0,
              "FoobarOS path preserved");
    }
    CHECK(find_label("FreeBSD") != NULL, "freebsd folder labeled FreeBSD");
    CHECK(has_vendor_folder("Microsoft"), "Microsoft vendor folder noted");
    CHECK(has_vendor_folder("FoobarOS"), "FoobarOS vendor folder noted");

    reset(0);
    add(0, "\\EFI\\UBUNTU\\SHIMX64.EFI");
    add(0, "\\EFI\\UBUNTU\\GRUBX64.EFI");
    bd_finalize(&R);
    CHECK(R.count == 1, "uppercase UBUNTU deduped");
    e = find_label("Ubuntu (via GRUB/shim)");
    CHECK(e != NULL, "EFI/UBUNTU uppercase still Ubuntu");
    if (e != NULL)
        CHECK(strcmp(e->vendor, "UBUNTU") == 0,
              "original vendor case preserved for display");
}

/* OEM firmware folders: .rcv-only yields no entry; .efi tools group last. */
static void test_firmware_folders(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    add(0, "\\EFI\\Dell\\Bios\\Recovery\\BIOS_CUR.rcv");
    add(0, "\\EFI\\Dell\\Bios\\Logs\\dell.log");
    bd_finalize(&R);
    CHECK(R.count == 1, "Dell .rcv recovery folder produces no boot entry");
    CHECK(has_vendor_folder("Dell"),
          "Dell vendor folder still noted for diagnostics");
    CHECK(count_kind(BD_KIND_FIRMWARE) == 0, "no firmware entry from .rcv");

    reset(0);
    add(0, "\\EFI\\Dell\\Diagnostics\\diag.efi");
    add(0, "\\EFI\\HP\\Tools\\hptool.efi");
    add(0, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    add(0, "\\EFI\\BOOT\\mystery.efi");
    bd_finalize(&R);
    CHECK(R.count == 4, "firmware tools plus Windows plus unknown");
    CHECK(R.entries[0].kind == BD_KIND_WINDOWS,
          "OS entries sort before firmware");
    CHECK(R.entries[R.count - 1].group == 1 ||
              R.entries[R.count - 2].group == 1,
          "firmware group sorts last");
    e = find_label("Dell firmware/diagnostics");
    CHECK(e != NULL, "Dell .efi tool labeled firmware/diagnostics");
    if (e != NULL) {
        CHECK(e->group == 1, "Dell tool in firmware group");
        CHECK(e->default_candidate == 0, "firmware never default");
    }
    e = find_label("HP firmware/diagnostics");
    CHECK(e != NULL, "HP .efi tool labeled firmware/diagnostics");
    if (e != NULL)
        CHECK(e->default_candidate == 0, "HP tool never default");
    e = find_label("Unknown EFI app");
    CHECK(e != NULL, "vendor-less tool stays unknown");
    if (e != NULL)
        CHECK(e->default_candidate == 0, "unknown never default");
}

static void test_haiku(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\BOOT\\haiku_loader.efi");
    bd_finalize(&R);
    e = find_label("Haiku");
    CHECK(e != NULL && e->kind == BD_KIND_HAIKU, "haiku_loader.efi is Haiku");

    reset(0);
    add(0, "\\EFI\\HAIKU\\BOOTX64.EFI");
    bd_finalize(&R);
    e = find_label("Haiku");
    CHECK(e != NULL && e->kind == BD_KIND_HAIKU,
          "EFI/HAIKU/BOOTX64.EFI is Haiku");

    reset(0);
    add(0, "\\EFI\\BOOT\\BOOTX64.EFI");
    bd_finalize(&R);
    CHECK(R.count == 1, "bare BOOTX64 is one entry");
    CHECK(count_kind(BD_KIND_HAIKU) == 0,
          "bare BOOTX64 is never guessed to be Haiku");
    e = find_label("Unknown EFI app");
    CHECK(e != NULL && e->kind == BD_KIND_UNKNOWN,
          "unidentified bare BOOTX64 stays unknown");
}

static void test_android(void)
{
    const bd_entry_t *e;
    /* android.cfg evidence labels the GRUB loader Android-x86. */
    reset(0);
    add(0, "\\EFI\\BOOT\\grubx64.efi");
    add(0, "\\EFI\\BOOT\\android.cfg");
    bd_finalize(&R);
    e = find_label("Android-x86");
    CHECK(e != NULL && e->kind == BD_KIND_ANDROID,
          "android.cfg + grub labeled Android-x86");
    CHECK(count_kind(BD_KIND_GRUB) == 0, "not generic GRUB with android.cfg");

    /* grub.cfg androidboot entry, kernel not on the ESP: GRUB fallback. */
    reset(0);
    add(0, "\\EFI\\BOOT\\grubx64.efi");
    CHECK(bd_add_config(&R, 0, "\\boot\\grub\\grub.cfg",
                        "menuentry 'Android-x86 9.0' {\n"
                        "  linux /android-9.0/kernel "
                        "androidboot.selinux=permissive SRC=/android-9.0\n"
                        "  initrd /android-9.0/initrd.img\n"
                        "}\n") == 0,
          "android grub.cfg accepted");
    bd_finalize(&R);
    e = find_label_contains("Android-x86");
    CHECK(e != NULL && e->kind == BD_KIND_ANDROID,
          "androidboot grub.cfg labeled Android-x86");
    if (e != NULL)
        CHECK(e->action == BD_ACTION_CHAINLOAD,
              "unreachable Android kernel uses GRUB fallback");

    /* Bliss OS derivative name from the menuentry title. */
    reset(0);
    add(0, "\\EFI\\BOOT\\grubx64.efi");
    CHECK(bd_add_config(&R, 0, "\\boot\\grub\\grub.cfg",
                        "menuentry 'Bliss OS 15' {\n"
                        "  linux /AndroidOS/kernel androidboot.x=1\n"
                        "  initrd /AndroidOS/initrd.img\n"
                        "}\n") == 0,
          "Bliss grub.cfg accepted");
    bd_finalize(&R);
    CHECK(find_label_contains("Bliss OS") != NULL,
          "Bliss derivative labeled Bliss OS");

    /* Android kernel+initrd on the ESP: direct, GRUB ignored. */
    reset(0);
    add(0, "\\EFI\\BOOT\\grubx64.efi");
    add(0, "\\AndroidOS\\kernel");
    add(0, "\\AndroidOS\\initrd.img");
    CHECK(bd_add_config(&R, 0, "\\boot\\grub\\grub.cfg",
                        "menuentry 'Android-x86' {\n"
                        "  linux /AndroidOS/kernel "
                        "androidboot.selinux=permissive SRC=/AndroidOS\n"
                        "  initrd /AndroidOS/initrd.img\n"
                        "}\n") == 0,
          "direct android grub.cfg accepted");
    bd_finalize(&R);
    e = find_label_contains("Android-x86 (direct)");
    CHECK(e != NULL, "reachable Android kernel labeled direct");
    if (e != NULL)
        CHECK(e->action == BD_ACTION_LINUX_DIRECT,
              "reachable Android kernel booted directly");

    /* Plain GRUB with no Android evidence stays generic. */
    reset(0);
    add(0, "\\EFI\\BOOT\\grubx64.efi");
    bd_finalize(&R);
    e = find_label("GRUB");
    CHECK(e != NULL && e->kind == BD_KIND_GRUB,
          "plain GRUB stays generic GRUB");
    CHECK(count_kind(BD_KIND_ANDROID) == 0, "plain GRUB is not Android");
}

static void test_libernt(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\LiberNT\\Boot\\winload.efi");
    add(0, "\\EFI\\LiberNT\\bootmgr.efi");
    add(0, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    bd_finalize(&R);
    CHECK(count_kind(BD_KIND_LIBERNT) == 1, "LiberNT deduped to one entry");
    e = find_label("LiberNT");
    CHECK(e != NULL, "LiberNT labeled LiberNT");
    if (e != NULL)
        CHECK(strstr(e->path, "bootmgr.efi") != NULL,
              "LiberNT boot manager preferred over winload.efi");
    CHECK(count_kind(BD_KIND_WINDOWS) == 1,
          "LiberNT winload never mislabeled Windows");

    /* The LibreNT spelling Asher wrote is detected too. */
    reset(0);
    add(0, "\\EFI\\LibreNT\\Boot\\winload.efi");
    bd_finalize(&R);
    CHECK(count_kind(BD_KIND_LIBERNT) == 1, "LibreNT spelling detected");
    CHECK(count_kind(BD_KIND_WINDOWS) == 0, "LibreNT is not Windows");
}

static void test_opencore_macos(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "\\EFI\\OC\\OpenCore.efi");
    add(0, "\\EFI\\OC\\config.plist");
    add(0, "\\EFI\\OC\\Drivers\\OpenRuntime.efi");
    add(0, "\\EFI\\OC\\Drivers\\HfsPlus.efi");
    add(0, "\\EFI\\OC\\Tools\\OpenShell.efi");
    add(0, "\\EFI\\BOOT\\BOOTX64.EFI");
    bd_finalize(&R);
    CHECK(R.count == 1,
          "OpenCore only: BOOT bootstrap deduped, Drivers/Tools excluded");
    e = find_label("macOS (OpenCore)");
    CHECK(e != NULL && e->kind == BD_KIND_MACOS_OPENCORE,
          "OpenCore + config.plist labeled macOS (OpenCore)");

    reset(0);
    add(0, "\\EFI\\OC\\OpenCore.efi");
    bd_finalize(&R);
    CHECK(find_label("OpenCore") != NULL,
          "OpenCore without config.plist labeled OpenCore");

    reset(0);
    add(0, "\\System\\Library\\CoreServices\\boot.efi");
    bd_finalize(&R);
    e = find_label("macOS");
    CHECK(e != NULL && e->kind == BD_KIND_MACOS, "Apple boot.efi is macOS");

    reset(0);
    add(0, "\\EFI\\Apple\\Firmware\\appletool.efi");
    bd_finalize(&R);
    e = find_label("Apple/macOS firmware");
    CHECK(e != NULL && e->kind == BD_KIND_MACOS,
          "EFI/Apple labeled Apple/macOS firmware");
    if (e != NULL)
        CHECK(e->default_candidate == 0, "Apple firmware not default");
}

static void test_signatures(void)
{
    static const uint8_t haiku_sig[] = "MZ....haiku_loader....";
    static const uint8_t oc_sig[] = "MZ....OpenCore....";
    static const uint8_t grub_sig[] = "MZ....GNU GRUB....";
    static const uint8_t android_sig[] = "MZ....Android....";
    static const uint8_t random_sig[] = {
        0x4d, 0x5a, 0x90, 0x00, 0x03, 0x00, 0x04, 0x00, 0xff, 0xff,
        0x00, 0x00, 0xb8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00
    };
    static const uint8_t prose_sig[] =
        "this unrelated binary mentions grub and haiku in lowercase prose";

    reset(0);
    CHECK(bd_add_signature(&R, 0, "\\EFI\\BOOT\\BOOTX64.EFI", haiku_sig,
                           sizeof(haiku_sig) - 1) == 0,
          "haiku signature accepted");
    bd_finalize(&R);
    CHECK(count_kind(BD_KIND_HAIKU) == 1,
          "signature identifies renamed Haiku loader");

    reset(0);
    CHECK(bd_add_signature(&R, 0, "\\EFI\\BOOT\\BOOTX64.EFI", oc_sig,
                           sizeof(oc_sig) - 1) == 0,
          "opencore signature accepted");
    bd_finalize(&R);
    CHECK(find_label("macOS (OpenCore)") != NULL,
          "signature identifies renamed OpenCore loader");

    reset(0);
    CHECK(bd_add_signature(&R, 0, "\\EFI\\BOOT\\BOOTIA32.EFI", grub_sig,
                           sizeof(grub_sig) - 1) == 0,
          "grub signature accepted");
    bd_finalize(&R);
    CHECK(count_kind(BD_KIND_GRUB) == 1,
          "signature identifies renamed GRUB loader");

    reset(0);
    CHECK(bd_add_signature(&R, 0, "\\EFI\\BOOT\\BOOTX64.EFI", android_sig,
                           sizeof(android_sig) - 1) == 0,
          "android signature accepted");
    bd_finalize(&R);
    CHECK(count_kind(BD_KIND_ANDROID) == 1,
          "signature identifies renamed Android loader");

    reset(0);
    CHECK(bd_add_signature(&R, 0, "\\EFI\\BOOT\\BOOTX64.EFI", random_sig,
                           sizeof(random_sig)) == 0,
          "random signature accepted");
    bd_finalize(&R);
    CHECK(R.count == 1 && R.entries[0].kind == BD_KIND_UNKNOWN,
          "random bytes do not false-positive");

    reset(0);
    CHECK(bd_add_signature(&R, 0, "\\EFI\\BOOT\\BOOTX64.EFI", prose_sig,
                           sizeof(prose_sig) - 1) == 0,
          "prose signature accepted");
    bd_finalize(&R);
    CHECK(R.count == 1 && R.entries[0].kind == BD_KIND_UNKNOWN,
          "lowercase prose does not false-positive");
}

static void test_fisixos_and_misc(void)
{
    const bd_entry_t *e;
    reset(0);
    add(0, "/EFI/FisixOS/BOOTX64.EFI");
    add(0, "/EFI/FisixOS/BOOTX64.EFI"); /* duplicate, slash form */
    add(0, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    add(0, "\\EFI\\refind\\refind_x64.efi");
    add(0, "\\EFI\\systemd\\systemd-bootx64.efi");
    bd_finalize(&R);
    CHECK(count_kind(BD_KIND_FISIXOS) == 1, "FisixOS deduped, slashes ok");
    CHECK(R.entries[0].kind == BD_KIND_FISIXOS, "FisixOS sorts first");
    CHECK(find_label("rEFInd") != NULL, "rEFInd detected");
    CHECK(find_label("systemd-boot") != NULL, "systemd-boot detected");

    /* Caller excludes the running bootloader itself. */
    reset(0);
    add(0, "\\EFI\\FisixOS\\BOOTX64.EFI");
    add(0, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
    CHECK(bd_exclude_path(&R, 0, "\\EFI\\FisixOS\\BOOTX64.EFI") == 0,
          "exclude path accepted");
    bd_finalize(&R);
    CHECK(R.count == 1 && count_kind(BD_KIND_FISIXOS) == 0,
          "excluded running bootloader dropped");

    /* Two menuentries, same kernel, different cmdlines: both selectable. */
    reset(0);
    add(0, "\\EFI\\ubuntu\\grubx64.efi");
    add(0, "\\vmlinuz.efi");
    add(0, "\\initrd.img");
    CHECK(bd_add_config(&R, 0, "\\EFI\\ubuntu\\grub.cfg",
                        "menuentry 'Ubuntu' {\n"
                        "  linux /vmlinuz.efi root=UUID=x ro quiet\n"
                        "  initrd /initrd.img\n"
                        "}\n"
                        "menuentry 'Ubuntu (recovery mode)' {\n"
                        "  linux /vmlinuz.efi root=UUID=x ro recovery\n"
                        "  initrd /initrd.img\n"
                        "}\n") == 0,
          "multi-entry grub.cfg accepted");
    bd_finalize(&R);
    CHECK(count_kind(BD_KIND_LINUX_DIRECT) == 2,
          "multiple kernels/entries stay individually selectable");
    e = find_label_contains("recovery");
    CHECK(e != NULL && strstr(e->cmdline, "recovery") != NULL,
          "recovery cmdline preserved separately");

    /* Bad input is rejected, kind names are stable. */
    reset(0);
    CHECK(bd_add_file(&R, 0, "") < 0, "empty path rejected");
    CHECK(bd_add_file(&R, 0, NULL) < 0, "NULL path rejected");
    CHECK(bd_add_config(&R, 0, "\\EFI\\ubuntu\\grub.cfg", NULL) < 0,
          "NULL config text rejected");
    CHECK(strcmp(bd_kind_name(BD_KIND_LINUX_DIRECT), "linux-direct") == 0,
          "kind name linux-direct");
    CHECK(strcmp(bd_kind_name(BD_KIND_FIRMWARE), "firmware") == 0,
          "kind name firmware");
    bd_finalize(&R);
    CHECK(R.count == 0, "empty ESP yields no entries");
}

int main(void)
{
    test_uki_over_grub();
    test_bls();
    test_bls_efi_uki();
    test_grub_cfg_direct();
    test_grub_fallback_ext4();
    test_pop_and_arch_kernels();
    test_vendor_folders();
    test_firmware_folders();
    test_haiku();
    test_android();
    test_libernt();
    test_opencore_macos();
    test_signatures();
    test_fisixos_and_misc();
    printf("bootdetect_host_test: %d checks, %d failures\n", checks,
           failures);
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
