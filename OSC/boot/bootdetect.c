/*
 * bootdetect.c - pure EFI boot-entry classifier. See bootdetect.h.
 * Freestanding-compatible: no allocation, no I/O, own string helpers.
 */
#include "bootdetect.h"

/* ------------------------------------------------------------------ */
/* Small string helpers (ASCII, case-insensitive where named ci_).     */
/* ------------------------------------------------------------------ */

static size_t bd_len(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0')
        n++;
    return n;
}

static void bd_zero(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    size_t i;
    for (i = 0; i < n; i++)
        b[i] = 0;
}

static void bd_copy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (cap == 0)
        return;
    while (src[i] != '\0' && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void bd_cat(char *dst, size_t cap, const char *src)
{
    size_t n = bd_len(dst);
    if (n < cap)
        bd_copy(dst + n, cap - n, src);
}

static char bd_lower(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return c;
}

static int bd_ci_equal(const char *a, const char *b)
{
    size_t i = 0;
    while (a[i] != '\0' && b[i] != '\0') {
        if (bd_lower(a[i]) != bd_lower(b[i]))
            return 0;
        i++;
    }
    return a[i] == b[i];
}

static int bd_ci_starts(const char *s, const char *prefix)
{
    size_t i = 0;
    while (prefix[i] != '\0') {
        if (s[i] == '\0' || bd_lower(s[i]) != bd_lower(prefix[i]))
            return 0;
        i++;
    }
    return 1;
}

static int bd_ci_ends(const char *s, const char *suffix)
{
    size_t n = bd_len(s);
    size_t m = bd_len(suffix);
    if (m > n)
        return 0;
    return bd_ci_equal(s + (n - m), suffix);
}

static int bd_ci_contains(const char *s, const char *needle)
{
    size_t i;
    size_t n = bd_len(s);
    size_t m = bd_len(needle);
    if (m == 0)
        return 1;
    if (m > n)
        return 0;
    for (i = 0; i + m <= n; i++) {
        size_t j = 0;
        while (j < m && bd_lower(s[i + j]) == bd_lower(needle[j]))
            j++;
        if (j == m)
            return 1;
    }
    return 0;
}

static int bd_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Normalize to a backslash path absolute from the ESP root.
 * Returns 0 on success, -1 on a bad or over-long path. */
static int bd_normalize(char *out, size_t cap, const char *in)
{
    size_t i;
    size_t o = 0;
    if (in == NULL || in[0] == '\0' || cap < 2)
        return -1;
    if (bd_len(in) >= cap)
        return -1;
    out[o++] = '\\';
    for (i = 0; in[i] != '\0'; i++) {
        char c = in[i];
        if (c == '/')
            c = '\\';
        if (c == '\\' && out[o - 1] == '\\')
            continue;
        if (o + 1 >= cap)
            return -1;
        out[o++] = c;
    }
    while (o > 1 && out[o - 1] == '\\')
        o--;
    out[o] = '\0';
    return 0;
}

static const char *bd_basename(const char *path)
{
    const char *base = path;
    size_t i;
    for (i = 0; path[i] != '\0'; i++) {
        if (path[i] == '\\')
            base = path + i + 1;
    }
    return base;
}

/* Directory part of a normalized path, e.g. \EFI\ubuntu (no trailing \). */
static void bd_dirname(char *out, size_t cap, const char *path)
{
    const char *base = bd_basename(path);
    size_t n = (size_t)(base - path);
    size_t i;
    if (n > 0 && path[n - 1] == '\\')
        n--;
    if (n == 0) {
        bd_copy(out, cap, "\\");
        return;
    }
    if (n + 1 > cap)
        n = cap - 1;
    for (i = 0; i < n; i++)
        out[i] = path[i];
    out[n] = '\0';
}

/* Basename without its final extension, e.g. "Ubuntu-6.8" for a UKI. */
static void bd_stem(char *out, size_t cap, const char *path)
{
    const char *base = bd_basename(path);
    size_t n = bd_len(base);
    size_t i;
    for (i = n; i > 0; i--) {
        if (base[i - 1] == '.') {
            n = i - 1;
            break;
        }
    }
    if (n + 1 > cap)
        n = cap - 1;
    for (i = 0; i < n; i++)
        out[i] = base[i];
    out[n] = '\0';
}

/* The \EFI\<Vendor>\ folder of a normalized path, original case.
 * Returns 1 if a vendor folder exists, else 0 (out is emptied). */
static int bd_vendor_of(const char *path, char *out, size_t cap)
{
    size_t i;
    size_t o = 0;
    out[0] = '\0';
    if (!bd_ci_starts(path, "\\EFI\\"))
        return 0;
    i = 5;
    while (path[i] != '\0' && path[i] != '\\') {
        if (o + 1 < cap)
            out[o++] = path[i];
        i++;
    }
    out[o] = '\0';
    /* \EFI\file.efi has no vendor folder; a vendor needs a child. */
    return path[i] == '\\' && o > 0;
}

static int bd_has_efi_suffix(const char *path)
{
    return bd_ci_ends(path, ".efi");
}

/* Loader companions that are never separate OS entries. */
static int bd_is_companion(const char *base)
{
    return bd_ci_equal(base, "mmx64.efi") || bd_ci_equal(base, "mmia32.efi") ||
           bd_ci_equal(base, "fbx64.efi") || bd_ci_equal(base, "fbia32.efi") ||
           bd_ci_equal(base, "winload.efi") ||
           bd_ci_equal(base, "winload.efi.mui") ||
           bd_ci_starts(base, "cdboot") ||
           bd_ci_starts(base, "memtest") ||
           bd_ci_equal(base, "bootstrap.efi");
}

static int bd_is_grub_name(const char *base)
{
    return bd_ci_equal(base, "grubx64.efi") ||
           bd_ci_equal(base, "grubia32.efi") ||
           bd_ci_equal(base, "grub.efi");
}

static int bd_is_shim_name(const char *base)
{
    return bd_ci_equal(base, "shimx64.efi") ||
           bd_ci_equal(base, "shimia32.efi") ||
           bd_ci_equal(base, "shim.efi");
}

static int bd_is_boot_fallback_name(const char *base)
{
    return bd_ci_equal(base, "bootx64.efi") ||
           bd_ci_equal(base, "bootia32.efi") ||
           bd_ci_equal(base, "bootaa64.efi");
}

/* EFISTUB kernel image names (with or without an .efi suffix). */
static int bd_is_kernel_name(const char *base)
{
    if (bd_ci_starts(base, "vmlinuz"))
        return 1;
    if (bd_ci_starts(base, "bzimage"))
        return 1;
    if (bd_ci_starts(base, "kernel") && bd_has_efi_suffix(base))
        return 1;
    return 0;
}

static int bd_is_initrd_name(const char *base)
{
    if (bd_ci_starts(base, "initrd"))
        return 1;
    if (bd_ci_starts(base, "initramfs"))
        return 1;
    if (bd_ci_starts(base, "microcode") || bd_ci_contains(base, "ucode"))
        return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Vendor-folder maps.                                                 */
/* ------------------------------------------------------------------ */

struct bd_vendor_map {
    const char *folder; /* lower-case \EFI\<folder> name */
    const char *label;
    int is_linux;
};

static const struct bd_vendor_map bd_os_map[] = {
    { "ubuntu", "Ubuntu", 1 },
    { "debian", "Debian", 1 },
    { "fedora", "Fedora", 1 },
    { "redhat", "Red Hat", 1 },
    { "rhel", "Red Hat", 1 },
    { "opensuse", "openSUSE", 1 },
    { "suse", "SUSE", 1 },
    { "gentoo", "Gentoo", 1 },
    { "arch", "Arch Linux", 1 },
    { "manjaro", "Manjaro", 1 },
    { "endeavouros", "EndeavourOS", 1 },
    { "pop_os", "Pop!_OS", 1 },
    { "elementary", "elementary OS", 1 },
    { "nixos", "NixOS", 1 },
    { "void", "Void Linux", 1 },
    { "alpine", "Alpine Linux", 1 },
    { "freebsd", "FreeBSD", 0 },
    { "openbsd", "OpenBSD", 0 },
    { "netbsd", "NetBSD", 0 },
    { "aros", "AROS", 0 },
    { NULL, NULL, 0 }
};

/* OEM/firmware folders: diagnostics, never an OS or the default. */
static const struct bd_vendor_map bd_firmware_map[] = {
    { "dell", "Dell", 0 },
    { "hp", "HP", 0 },
    { "hpe", "HPE", 0 },
    { "lenovo", "Lenovo", 0 },
    { "asus", "ASUS", 0 },
    { "msi", "MSI", 0 },
    { "gigabyte", "GIGABYTE", 0 },
    { "acer", "Acer", 0 },
    { "sony", "Sony", 0 },
    { "vaio", "VAIO", 0 },
    { "fujitsu", "Fujitsu", 0 },
    { "ami", "AMI", 0 },
    { "insyde", "Insyde", 0 },
    { "phoenix", "Phoenix", 0 },
    { "intel firmware", "Intel Firmware", 0 },
    { "intel", "Intel", 0 },
    { "amd", "AMD", 0 },
    { "acronis", "Acronis", 0 },
    { NULL, NULL, 0 }
};

/* OS label for a vendor folder, or NULL. Handles Pop_OS-<uuid> and
 * openSUSE variants (opensuse-tumbleweed, opensuse-leap, ...). */
static const char *bd_os_label_for_vendor(const char *vendor, int *is_linux)
{
    int i;
    if (bd_ci_starts(vendor, "pop_os")) {
        *is_linux = 1;
        return "Pop!_OS";
    }
    if (bd_ci_starts(vendor, "opensuse")) {
        *is_linux = 1;
        return "openSUSE";
    }
    for (i = 0; bd_os_map[i].folder != NULL; i++) {
        if (bd_ci_equal(vendor, bd_os_map[i].folder)) {
            *is_linux = bd_os_map[i].is_linux;
            return bd_os_map[i].label;
        }
    }
    return NULL;
}

static const char *bd_firmware_label_for_vendor(const char *vendor)
{
    int i;
    for (i = 0; bd_firmware_map[i].folder != NULL; i++) {
        if (bd_ci_equal(vendor, bd_firmware_map[i].folder))
            return bd_firmware_map[i].label;
    }
    return NULL;
}

static int bd_vendor_is_libernt(const char *vendor)
{
    /* Project spelling is LiberNT; also accept the LibreNT spelling. */
    return bd_ci_equal(vendor, "libernt") || bd_ci_equal(vendor, "librent");
}

/* Two vendor strings naming the same distro/install family. */
static int bd_same_distro(const char *a, const char *b)
{
    if (a[0] == '\0' || b[0] == '\0')
        return 0;
    if (bd_ci_equal(a, b))
        return 1;
    if (bd_ci_starts(a, "pop_os") && bd_ci_starts(b, "pop_os"))
        return 1;
    if (bd_ci_starts(a, "opensuse") && bd_ci_starts(b, "opensuse"))
        return 1;
    if ((bd_ci_equal(a, "redhat") || bd_ci_equal(a, "rhel")) &&
        (bd_ci_equal(b, "redhat") || bd_ci_equal(b, "rhel")))
        return 1;
    return 0;
}

/* Infer a distro key/label from free text (menuentry title etc.). */
static const char *bd_infer_distro(const char *text, const char **key_out)
{
    static const struct {
        const char *needle;
        const char *key;
        const char *label;
    } hints[] = {
        { "ubuntu", "ubuntu", "Ubuntu" },
        { "debian", "debian", "Debian" },
        { "fedora", "fedora", "Fedora" },
        { "endeavouros", "endeavouros", "EndeavourOS" },
        { "manjaro", "manjaro", "Manjaro" },
        { "pop!_os", "pop_os", "Pop!_OS" },
        { "pop_os", "pop_os", "Pop!_OS" },
        { "elementary", "elementary", "elementary OS" },
        { "nixos", "nixos", "NixOS" },
        { "opensuse", "opensuse", "openSUSE" },
        { "gentoo", "gentoo", "Gentoo" },
        { "alpine", "alpine", "Alpine Linux" },
        { "arch linux", "arch", "Arch Linux" },
        { "arch", "arch", "Arch Linux" },
        { "void", "void", "Void Linux" },
        { "red hat", "redhat", "Red Hat" },
        { NULL, NULL, NULL }
    };
    int i;
    *key_out = "";
    if (text == NULL)
        return NULL;
    for (i = 0; hints[i].needle != NULL; i++) {
        if (bd_ci_contains(text, hints[i].needle)) {
            *key_out = hints[i].key;
            return hints[i].label;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Recording inputs.                                                   */
/* ------------------------------------------------------------------ */

void bd_init(bd_result_t *r, int secure_boot)
{
    if (r == NULL)
        return;
    bd_zero(r, sizeof(*r));
    r->secure_boot = secure_boot ? 1 : 0;
}

static void bd_record_vendor_folder(bd_result_t *r, const char *path)
{
    char vendor[BD_VENDOR_MAX];
    int i;
    if (!bd_vendor_of(path, vendor, sizeof(vendor)))
        return;
    for (i = 0; i < r->vendor_folder_count; i++) {
        if (bd_ci_equal(r->vendor_folders[i], vendor))
            return;
    }
    if (r->vendor_folder_count < BD_MAX_VENDOR_FOLDERS) {
        bd_copy(r->vendor_folders[r->vendor_folder_count], BD_VENDOR_MAX,
                vendor);
        r->vendor_folder_count++;
    }
}

static int bd_record_file(bd_result_t *r, int fs_index, const char *path)
{
    char norm[BD_PATH_MAX];
    int i;
    if (bd_normalize(norm, sizeof(norm), path) != 0)
        return -1;
    bd_record_vendor_folder(r, norm);
    for (i = 0; i < r->file_count; i++) {
        if (r->files[i].fs_index == fs_index &&
            bd_ci_equal(r->files[i].path, norm))
            return 0;
    }
    if (r->file_count >= BD_MAX_FILES)
        return -2;
    r->files[r->file_count].fs_index = fs_index;
    bd_copy(r->files[r->file_count].path, BD_PATH_MAX, norm);
    r->file_count++;
    return 0;
}

int bd_add_file(bd_result_t *r, int fs_index, const char *path)
{
    if (r == NULL || path == NULL)
        return -1;
    return bd_record_file(r, fs_index, path);
}

int bd_exclude_path(bd_result_t *r, int fs_index, const char *path)
{
    char norm[BD_PATH_MAX];
    int i;
    if (r == NULL || path == NULL)
        return -1;
    if (bd_normalize(norm, sizeof(norm), path) != 0)
        return -1;
    for (i = 0; i < r->excluded_count; i++) {
        if (r->excluded[i].fs_index == fs_index &&
            bd_ci_equal(r->excluded[i].path, norm))
            return 0;
    }
    if (r->excluded_count >= BD_MAX_EXCLUDED)
        return -2;
    r->excluded[r->excluded_count].fs_index = fs_index;
    bd_copy(r->excluded[r->excluded_count].path, BD_PATH_MAX, norm);
    r->excluded_count++;
    return 0;
}

static int bd_is_excluded(const bd_result_t *r, int fs_index,
                          const char *path)
{
    int i;
    for (i = 0; i < r->excluded_count; i++) {
        if (r->excluded[i].fs_index == fs_index &&
            bd_ci_equal(r->excluded[i].path, path))
            return 1;
    }
    return 0;
}

static int bd_file_exists(const bd_result_t *r, int fs_index,
                          const char *path)
{
    char norm[BD_PATH_MAX];
    int i;
    if (bd_normalize(norm, sizeof(norm), path) != 0)
        return 0;
    for (i = 0; i < r->file_count; i++) {
        if (r->files[i].fs_index == fs_index &&
            bd_ci_equal(r->files[i].path, norm))
            return 1;
    }
    return 0;
}

/* Exact-case-sensitive byte substring search over a bounded prefix. */
static int bd_bytes_contain(const uint8_t *data, size_t len,
                            const char *needle)
{
    size_t n = bd_len(needle);
    size_t i;
    if (n == 0 || n > len)
        return 0;
    for (i = 0; i + n <= len; i++) {
        size_t j = 0;
        while (j < n && data[i + j] == (uint8_t)needle[j])
            j++;
        if (j == n)
            return 1;
    }
    return 0;
}

int bd_add_signature(bd_result_t *r, int fs_index, const char *path,
                     const uint8_t *data, size_t len)
{
    char norm[BD_PATH_MAX];
    size_t scan = len;
    int hint = BD_KIND_UNKNOWN;
    int rc;
    if (r == NULL || path == NULL || (data == NULL && len > 0))
        return -1;
    if (bd_normalize(norm, sizeof(norm), path) != 0)
        return -1;
    rc = bd_record_file(r, fs_index, norm);
    if (rc != 0)
        return rc;
    if (scan > 262144u)
        scan = 262144u;
    /* Strong exact strings only, so unrelated binaries stay unknown. */
    if (bd_bytes_contain(data, scan, "haiku_loader") ||
        bd_bytes_contain(data, scan, "Haiku"))
        hint = BD_KIND_HAIKU;
    else if (bd_bytes_contain(data, scan, "OpenCore"))
        hint = BD_KIND_MACOS_OPENCORE;
    else if (bd_bytes_contain(data, scan, "Android"))
        hint = BD_KIND_ANDROID;
    else if (bd_bytes_contain(data, scan, "GRUB"))
        hint = BD_KIND_GRUB;
    if (r->signature_count >= BD_MAX_SIGNATURES)
        return -2;
    r->signatures[r->signature_count].fs_index = fs_index;
    r->signatures[r->signature_count].kind_hint = hint;
    bd_copy(r->signatures[r->signature_count].path, BD_PATH_MAX, norm);
    r->signature_count++;
    return 0;
}

static int bd_signature_hint(const bd_result_t *r, int fs_index,
                             const char *path)
{
    int i;
    for (i = 0; i < r->signature_count; i++) {
        if (r->signatures[i].fs_index == fs_index &&
            bd_ci_equal(r->signatures[i].path, path))
            return r->signatures[i].kind_hint;
    }
    return BD_KIND_UNKNOWN;
}

/* ------------------------------------------------------------------ */
/* Config parsing: grub.cfg / android.cfg / BLS loader entries.        */
/* ------------------------------------------------------------------ */

static const char *bd_skip_space(const char *s)
{
    while (*s != '\0' && bd_is_space(*s))
        s++;
    return s;
}

/* Copy the first whitespace-delimited token; return the rest. */
static const char *bd_next_token(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    s = bd_skip_space(s);
    while (*s != '\0' && !bd_is_space(*s)) {
        if (o + 1 < cap)
            out[o++] = *s;
        s++;
    }
    if (cap > 0)
        out[o] = '\0';
    return bd_skip_space(s);
}

static void bd_trim_copy(char *dst, size_t cap, const char *src)
{
    size_t n;
    src = bd_skip_space(src);
    bd_copy(dst, cap, src);
    n = bd_len(dst);
    while (n > 0 && bd_is_space(dst[n - 1]))
        dst[--n] = '\0';
}

/* Strip a GRUB device prefix and quotes: (hd0,gpt2)/vmlinuz -> /vmlinuz */
static void bd_clean_config_path(char *out, size_t cap, const char *in)
{
    char tmp[BD_PATH_MAX];
    const char *p = in;
    size_t n;
    bd_trim_copy(tmp, sizeof(tmp), in);
    p = tmp;
    if (p[0] == '(') {
        while (*p != '\0' && *p != ')')
            p++;
        if (*p == ')')
            p++;
    }
    bd_copy(out, cap, p);
    n = bd_len(out);
    if (n >= 2 && ((out[0] == '"' && out[n - 1] == '"') ||
                   (out[0] == '\'' && out[n - 1] == '\''))) {
        size_t i;
        for (i = 0; i + 2 < n; i++)
            out[i] = out[i + 1];
        out[n - 2] = '\0';
    }
}

static void bd_config_add_initrd(bd_config_rec_t *cfg, const char *path)
{
    char clean[BD_PATH_MAX];
    char norm[BD_PATH_MAX];
    int i;
    if (cfg->initrd_count >= BD_MAX_INITRD)
        return;
    bd_clean_config_path(clean, sizeof(clean), path);
    if (bd_normalize(norm, sizeof(norm), clean) != 0)
        return;
    for (i = 0; i < cfg->initrd_count; i++) {
        if (bd_ci_equal(cfg->initrd[i], norm))
            return;
    }
    bd_copy(cfg->initrd[cfg->initrd_count], BD_PATH_MAX, norm);
    cfg->initrd_count++;
}

static int bd_text_has_android_evidence(const char *s)
{
    return bd_ci_contains(s, "androidboot.") ||
           bd_ci_contains(s, "src=/android-") ||
           bd_ci_contains(s, "/androidos/") ||
           bd_ci_contains(s, "android-x86") ||
           bd_ci_contains(s, "bliss");
}

static void bd_config_finish(bd_result_t *r, bd_config_rec_t *cfg,
                             int force_android)
{
    int i;
    if (cfg->kernel[0] == '\0' && cfg->efi_path[0] == '\0')
        return;
    if (force_android ||
        bd_text_has_android_evidence(cfg->title) ||
        bd_text_has_android_evidence(cfg->cmdline) ||
        bd_text_has_android_evidence(cfg->kernel)) {
        cfg->is_android = 1;
    }
    for (i = 0; i < cfg->initrd_count; i++) {
        if (bd_text_has_android_evidence(cfg->initrd[i]))
            cfg->is_android = 1;
    }
    if (cfg->is_android) {
        if (bd_ci_contains(cfg->title, "bliss") ||
            bd_ci_contains(cfg->cmdline, "bliss"))
            bd_copy(cfg->android_label, BD_LABEL_MAX, "Bliss OS");
        else
            bd_copy(cfg->android_label, BD_LABEL_MAX, "Android-x86");
    }
    /* Dedupe identical parsed entries (same config fed twice). */
    for (i = 0; i < r->config_count; i++) {
        bd_config_rec_t *e = &r->configs[i];
        if (e->fs_index == cfg->fs_index &&
            bd_ci_equal(e->kernel, cfg->kernel) &&
            bd_ci_equal(e->efi_path, cfg->efi_path) &&
            bd_ci_equal(e->cmdline, cfg->cmdline) &&
            bd_ci_equal(e->title, cfg->title))
            return;
    }
    if (r->config_count >= BD_MAX_CONFIG_ENTRIES)
        return;
    r->configs[r->config_count] = *cfg;
    r->config_count++;
}

static void bd_parse_bls(bd_result_t *r, int fs_index, const char *norm_path,
                         const char *text)
{
    bd_config_rec_t cfg;
    const char *p = text;
    bd_zero(&cfg, sizeof(cfg));
    cfg.fs_index = fs_index;
    cfg.is_bls = 1;
    bd_copy(cfg.config_path, BD_PATH_MAX, norm_path);
    while (*p != '\0') {
        char line[1024];
        char key[64];
        const char *rest;
        size_t o = 0;
        while (*p != '\0' && *p != '\n') {
            if (o + 1 < sizeof(line))
                line[o++] = *p;
            p++;
        }
        if (*p == '\n')
            p++;
        line[o] = '\0';
        rest = bd_next_token(line, key, sizeof(key));
        if (key[0] == '\0' || key[0] == '#')
            continue;
        if (bd_ci_equal(key, "title")) {
            bd_trim_copy(cfg.title, BD_LABEL_MAX, rest);
        } else if (bd_ci_equal(key, "linux")) {
            char clean[BD_PATH_MAX];
            bd_clean_config_path(clean, sizeof(clean), rest);
            bd_normalize(cfg.kernel, BD_PATH_MAX, clean);
        } else if (bd_ci_equal(key, "efi")) {
            char clean[BD_PATH_MAX];
            bd_clean_config_path(clean, sizeof(clean), rest);
            bd_normalize(cfg.efi_path, BD_PATH_MAX, clean);
        } else if (bd_ci_equal(key, "initrd")) {
            bd_config_add_initrd(&cfg, rest);
        } else if (bd_ci_equal(key, "options")) {
            bd_trim_copy(cfg.cmdline, BD_CMDLINE_MAX, rest);
        }
    }
    bd_config_finish(r, &cfg, 0);
}

static void bd_parse_loader_conf(bd_result_t *r, const char *text)
{
    const char *p = text;
    while (*p != '\0') {
        char line[512];
        char key[64];
        const char *rest;
        size_t o = 0;
        while (*p != '\0' && *p != '\n') {
            if (o + 1 < sizeof(line))
                line[o++] = *p;
            p++;
        }
        if (*p == '\n')
            p++;
        line[o] = '\0';
        rest = bd_next_token(line, key, sizeof(key));
        if (bd_ci_equal(key, "default"))
            bd_trim_copy(r->bls_default, BD_LABEL_MAX, rest);
    }
}

static void bd_parse_grub(bd_result_t *r, int fs_index,
                          const char *norm_path, const char *text)
{
    bd_config_rec_t cfg;
    const char *p = text;
    int have_cfg = 0;
    int force_android =
        bd_ci_equal(bd_basename(norm_path), "android.cfg");
    bd_zero(&cfg, sizeof(cfg));
    cfg.fs_index = fs_index;
    bd_copy(cfg.config_path, BD_PATH_MAX, norm_path);
    while (*p != '\0') {
        char line[1024];
        char cmd[64];
        const char *rest;
        const char *trimmed;
        size_t o = 0;
        while (*p != '\0' && *p != '\n') {
            if (o + 1 < sizeof(line))
                line[o++] = *p;
            p++;
        }
        if (*p == '\n')
            p++;
        line[o] = '\0';
        trimmed = bd_skip_space(line);
        if (trimmed[0] == '\0' || trimmed[0] == '#')
            continue;
        rest = bd_next_token(trimmed, cmd, sizeof(cmd));
        if (bd_ci_equal(cmd, "menuentry")) {
            const char *q;
            if (have_cfg)
                bd_config_finish(r, &cfg, force_android);
            bd_zero(&cfg, sizeof(cfg));
            cfg.fs_index = fs_index;
            bd_copy(cfg.config_path, BD_PATH_MAX, norm_path);
            have_cfg = 1;
            q = bd_skip_space(rest);
            if (*q == '\'' || *q == '"') {
                char quote = *q++;
                size_t t = 0;
                while (*q != '\0' && *q != quote) {
                    if (t + 1 < BD_LABEL_MAX)
                        cfg.title[t++] = *q;
                    q++;
                }
                cfg.title[t] = '\0';
            } else {
                bd_next_token(q, cfg.title, BD_LABEL_MAX);
            }
        } else if (bd_ci_equal(cmd, "linux") ||
                   bd_ci_equal(cmd, "linuxefi") ||
                   bd_ci_equal(cmd, "linux16")) {
            char token[BD_PATH_MAX];
            char clean[BD_PATH_MAX];
            const char *args;
            if (!have_cfg) {
                have_cfg = 1;
            }
            args = bd_next_token(rest, token, sizeof(token));
            bd_clean_config_path(clean, sizeof(clean), token);
            bd_normalize(cfg.kernel, BD_PATH_MAX, clean);
            /* Options verbatim; never invent root= or anything else. */
            bd_trim_copy(cfg.cmdline, BD_CMDLINE_MAX, args);
        } else if (bd_ci_equal(cmd, "initrd") ||
                   bd_ci_equal(cmd, "initrdefi")) {
            const char *s = rest;
            if (!have_cfg)
                have_cfg = 1;
            while (*bd_skip_space(s) != '\0') {
                char token[BD_PATH_MAX];
                s = bd_next_token(s, token, sizeof(token));
                bd_config_add_initrd(&cfg, token);
            }
        } else if (bd_ci_equal(cmd, "chainloader")) {
            char token[BD_PATH_MAX];
            char clean[BD_PATH_MAX];
            if (!have_cfg)
                have_cfg = 1;
            bd_next_token(rest, token, sizeof(token));
            bd_clean_config_path(clean, sizeof(clean), token);
            bd_normalize(cfg.efi_path, BD_PATH_MAX, clean);
        }
    }
    if (have_cfg)
        bd_config_finish(r, &cfg, force_android);
}

int bd_add_config(bd_result_t *r, int fs_index, const char *path,
                  const char *text)
{
    char norm[BD_PATH_MAX];
    int rc;
    if (r == NULL || path == NULL || text == NULL)
        return -1;
    if (bd_normalize(norm, sizeof(norm), path) != 0)
        return -1;
    rc = bd_record_file(r, fs_index, norm);
    if (rc != 0)
        return rc;
    if (bd_ci_contains(norm, "\\loader\\entries\\") &&
        bd_ci_ends(norm, ".conf"))
        bd_parse_bls(r, fs_index, norm, text);
    else if (bd_ci_ends(norm, "\\loader\\loader.conf"))
        bd_parse_loader_conf(r, text);
    else
        bd_parse_grub(r, fs_index, norm, text);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Entry construction.                                                 */
/* ------------------------------------------------------------------ */

static void bd_entry_init(bd_entry_t *e, int fs_index, const char *path,
                          const char *label, const char *vendor, int kind,
                          int action, int group, int default_candidate)
{
    bd_zero(e, sizeof(*e));
    e->fs_index = fs_index;
    bd_copy(e->path, BD_PATH_MAX, path);
    bd_copy(e->label, BD_LABEL_MAX, label);
    bd_copy(e->vendor, BD_VENDOR_MAX, vendor);
    e->kind = kind;
    e->action = action;
    e->group = group;
    e->default_candidate = default_candidate;
}

/* Add an entry, deduplicating identical fs+path+cmdline. A duplicate
 * merges fallback/initrd details into the existing entry. */
static int bd_commit_entry(bd_result_t *r, const bd_entry_t *e)
{
    int i;
    if (bd_is_excluded(r, e->fs_index, e->path))
        return -1;
    for (i = 0; i < r->count; i++) {
        bd_entry_t *x = &r->entries[i];
        if (x->fs_index == e->fs_index && bd_ci_equal(x->path, e->path) &&
            bd_ci_equal(x->cmdline, e->cmdline)) {
            int j;
            if (x->fallback_path[0] == '\0' && e->fallback_path[0] != '\0')
                bd_copy(x->fallback_path, BD_PATH_MAX, e->fallback_path);
            if (x->cmdline[0] == '\0' && e->cmdline[0] != '\0')
                bd_copy(x->cmdline, BD_CMDLINE_MAX, e->cmdline);
            for (j = 0; j < e->initrd_count &&
                        x->initrd_count < BD_MAX_INITRD; j++) {
                int k;
                int seen = 0;
                for (k = 0; k < x->initrd_count; k++) {
                    if (bd_ci_equal(x->initrd[k], e->initrd[j]))
                        seen = 1;
                }
                if (!seen) {
                    bd_copy(x->initrd[x->initrd_count], BD_PATH_MAX,
                            e->initrd[j]);
                    x->initrd_count++;
                }
            }
            if (e->default_candidate > x->default_candidate)
                x->default_candidate = e->default_candidate;
            return i;
        }
    }
    if (r->count >= BD_MAX_ENTRIES)
        return -1;
    r->entries[r->count] = *e;
    return r->count++;
}

static int bd_entry_path_exists(const bd_result_t *r, int fs_index,
                                const char *path)
{
    int i;
    for (i = 0; i < r->count; i++) {
        if (r->entries[i].fs_index == fs_index &&
            bd_ci_equal(r->entries[i].path, path))
            return 1;
    }
    return 0;
}

static int bd_has_kind_on_fs(const bd_result_t *r, int fs_index, int kind)
{
    int i;
    for (i = 0; i < r->count; i++) {
        if (r->entries[i].fs_index == fs_index &&
            r->entries[i].kind == kind)
            return 1;
    }
    return 0;
}

/* Pair initrd/microcode images sitting beside a kernel. */
static void bd_pair_initrds(bd_result_t *r, bd_entry_t *e)
{
    char dir[BD_PATH_MAX];
    int i;
    bd_dirname(dir, sizeof(dir), e->path);
    for (i = 0; i < r->file_count && e->initrd_count < BD_MAX_INITRD; i++) {
        char fdir[BD_PATH_MAX];
        const char *base;
        int j;
        int seen = 0;
        if (r->files[i].fs_index != e->fs_index)
            continue;
        if (bd_ci_equal(r->files[i].path, e->path))
            continue;
        base = bd_basename(r->files[i].path);
        if (!bd_is_initrd_name(base))
            continue;
        bd_dirname(fdir, sizeof(fdir), r->files[i].path);
        if (!bd_ci_equal(fdir, dir))
            continue;
        for (j = 0; j < e->initrd_count; j++) {
            if (bd_ci_equal(e->initrd[j], r->files[i].path))
                seen = 1;
        }
        if (!seen) {
            bd_copy(e->initrd[e->initrd_count], BD_PATH_MAX,
                    r->files[i].path);
            e->initrd_count++;
        }
    }
}

/* Choose a GRUB/shim loader on a filesystem, optionally restricted to
 * one vendor folder. Secure Boot needs the signed shim; otherwise GRUB
 * is preferred, with the other as backup. */
static int bd_choose_grub_shim(bd_result_t *r, int fs_index,
                               const char *vendor, char *out, size_t cap)
{
    char shim[BD_PATH_MAX];
    char grub[BD_PATH_MAX];
    int i;
    shim[0] = '\0';
    grub[0] = '\0';
    for (i = 0; i < r->file_count; i++) {
        char fvendor[BD_VENDOR_MAX];
        const char *base;
        if (r->files[i].fs_index != fs_index)
            continue;
        if (bd_is_excluded(r, fs_index, r->files[i].path))
            continue;
        if (vendor != NULL && vendor[0] != '\0') {
            if (!bd_vendor_of(r->files[i].path, fvendor, sizeof(fvendor)) ||
                !bd_same_distro(fvendor, vendor))
                continue;
        }
        base = bd_basename(r->files[i].path);
        if (bd_is_shim_name(base) && shim[0] == '\0')
            bd_copy(shim, sizeof(shim), r->files[i].path);
        else if (bd_is_grub_name(base) && grub[0] == '\0')
            bd_copy(grub, sizeof(grub), r->files[i].path);
    }
    if (r->secure_boot && shim[0] != '\0') {
        bd_copy(out, cap, shim);
        return 1;
    }
    if (grub[0] != '\0') {
        bd_copy(out, cap, grub);
        return 1;
    }
    if (shim[0] != '\0') {
        bd_copy(out, cap, shim);
        return 1;
    }
    return 0;
}

static int bd_find_basename(bd_result_t *r, int fs_index, const char *name,
                            char *out, size_t cap)
{
    int i;
    for (i = 0; i < r->file_count; i++) {
        if (r->files[i].fs_index != fs_index)
            continue;
        if (bd_is_excluded(r, fs_index, r->files[i].path))
            continue;
        if (bd_ci_equal(bd_basename(r->files[i].path), name)) {
            bd_copy(out, cap, r->files[i].path);
            return 1;
        }
    }
    return 0;
}

/* Unique filesystem indexes present in the recorded files. */
static int bd_collect_fs(bd_result_t *r, int *out, int cap)
{
    int n = 0;
    int i;
    for (i = 0; i < r->file_count; i++) {
        int j;
        int seen = 0;
        for (j = 0; j < n; j++) {
            if (out[j] == r->files[i].fs_index)
                seen = 1;
        }
        if (!seen && n < cap)
            out[n++] = r->files[i].fs_index;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Entries from parsed config evidence (BLS / grub.cfg / android.cfg). */
/* ------------------------------------------------------------------ */

/* Case-insensitive match with '*' wildcards (loader.conf patterns). */
static int bd_pattern_match(const char *pattern, const char *text)
{
    const char *star_pat = NULL;
    const char *star_text = NULL;
    while (*text != '\0') {
        if (*pattern == '*') {
            star_pat = pattern++;
            star_text = text;
        } else if (bd_lower(*pattern) == bd_lower(*text)) {
            pattern++;
            text++;
        } else if (star_pat != NULL) {
            pattern = star_pat + 1;
            text = ++star_text;
        } else {
            return 0;
        }
    }
    while (*pattern == '*')
        pattern++;
    return *pattern == '\0';
}

static int bd_bls_default_matches(bd_result_t *r, bd_config_rec_t *cfg)
{
    char stem[BD_LABEL_MAX];
    if (r->bls_default[0] == '\0')
        return 0;
    bd_stem(stem, sizeof(stem), cfg->config_path);
    return bd_pattern_match(r->bls_default, bd_basename(cfg->config_path)) ||
           bd_pattern_match(r->bls_default, stem) ||
           bd_pattern_match(r->bls_default, cfg->title);
}

static void bd_entries_from_configs(bd_result_t *r)
{
    int i;
    for (i = 0; i < r->config_count; i++) {
        bd_config_rec_t *cfg = &r->configs[i];
        char cfg_vendor[BD_VENDOR_MAX];
        char vendor[BD_VENDOR_MAX];
        const char *distro_key = "";
        const char *distro_label;
        char fallback[BD_PATH_MAX];
        int have_fallback;
        bd_entry_t e;

        if (!bd_vendor_of(cfg->config_path, cfg_vendor, sizeof(cfg_vendor)))
            cfg_vendor[0] = '\0';
        distro_label = bd_infer_distro(cfg->title, &distro_key);
        if (distro_label == NULL)
            distro_label = bd_infer_distro(cfg->kernel, &distro_key);
        if (cfg_vendor[0] != '\0' &&
            bd_os_label_for_vendor(cfg_vendor, &(int){0}) != NULL) {
            bd_copy(vendor, sizeof(vendor), cfg_vendor);
            if (distro_label == NULL)
                distro_label =
                    bd_os_label_for_vendor(cfg_vendor, &(int){0});
        } else if (distro_key[0] != '\0') {
            bd_copy(vendor, sizeof(vendor), distro_key);
        } else {
            bd_copy(vendor, sizeof(vendor), cfg_vendor);
        }

        fallback[0] = '\0';
        have_fallback = bd_choose_grub_shim(r, cfg->fs_index, vendor,
                                            fallback, sizeof(fallback));
        if (!have_fallback)
            have_fallback = bd_choose_grub_shim(r, cfg->fs_index, NULL,
                                                fallback, sizeof(fallback));
        if (!have_fallback && cfg->is_bls)
            have_fallback = bd_find_basename(r, cfg->fs_index,
                                             "systemd-bootx64.efi",
                                             fallback, sizeof(fallback));
        if (!have_fallback && cfg->is_android)
            have_fallback = bd_find_basename(r, cfg->fs_index, "bootx64.efi",
                                             fallback, sizeof(fallback));

        if (cfg->efi_path[0] != '\0' && cfg->kernel[0] == '\0') {
            char label[BD_LABEL_MAX];
            char evendor[BD_VENDOR_MAX];
            int is_uki;
            if (!bd_vendor_of(cfg->efi_path, evendor, sizeof(evendor)))
                bd_copy(evendor, sizeof(evendor), vendor);
            is_uki = bd_ci_equal(evendor, "linux");
            if (cfg->title[0] != '\0') {
                bd_copy(label, sizeof(label), cfg->title);
            } else {
                bd_stem(label, sizeof(label), cfg->efi_path);
                if (is_uki)
                    bd_cat(label, sizeof(label), " (direct)");
            }
            bd_entry_init(&e, cfg->fs_index, cfg->efi_path, label, evendor,
                          is_uki ? BD_KIND_LINUX_DIRECT : BD_KIND_VENDOR_OS,
                          is_uki ? BD_ACTION_LINUX_DIRECT
                                 : BD_ACTION_CHAINLOAD,
                          0, 1);
            { int idx = bd_commit_entry(r, &e); if (idx >= 0 && bd_bls_default_matches(r, cfg)) r->entries[idx].default_candidate = 2; }
            continue;
        }
        if (cfg->kernel[0] == '\0')
            continue;

        if (bd_file_exists(r, cfg->fs_index, cfg->kernel)) {
            /* Direct boot: reproduce kernel/initrd/cmdline, GRUB is
             * read for evidence but never executed. */
            char label[BD_LABEL_MAX];
            int j;
            if (cfg->is_android) {
                bd_copy(label, sizeof(label), cfg->android_label);
                bd_cat(label, sizeof(label), " (direct)");
            } else if (cfg->is_bls && cfg->title[0] != '\0') {
                bd_copy(label, sizeof(label), cfg->title);
            } else if (cfg->title[0] != '\0') {
                bd_copy(label, sizeof(label), cfg->title);
                if (!bd_ci_contains(label, "(direct)"))
                    bd_cat(label, sizeof(label), " (direct)");
            } else if (distro_label != NULL) {
                bd_copy(label, sizeof(label), distro_label);
                bd_cat(label, sizeof(label), " (direct)");
            } else {
                bd_copy(label, sizeof(label), "Linux (direct)");
            }
            bd_entry_init(&e, cfg->fs_index, cfg->kernel, label, vendor,
                          cfg->is_android ? BD_KIND_ANDROID
                                          : BD_KIND_LINUX_DIRECT,
                          BD_ACTION_LINUX_DIRECT, 0, 1);
            bd_copy(e.cmdline, BD_CMDLINE_MAX, cfg->cmdline);
            for (j = 0; j < cfg->initrd_count; j++) {
                bd_copy(e.initrd[e.initrd_count], BD_PATH_MAX,
                        cfg->initrd[j]);
                e.initrd_count++;
            }
            if (e.initrd_count == 0)
                bd_pair_initrds(r, &e);
            if (have_fallback && !bd_ci_equal(fallback, cfg->kernel))
                bd_copy(e.fallback_path, BD_PATH_MAX, fallback);
            { int idx = bd_commit_entry(r, &e); if (idx >= 0 && bd_bls_default_matches(r, cfg)) r->entries[idx].default_candidate = 2; }
        } else if (have_fallback) {
            /* Kernel is not on a SimpleFileSystem (typical ext4/btrfs
             * /boot): honest, labeled GRUB/shim fallback. */
            char label[BD_LABEL_MAX];
            if (cfg->is_android) {
                bd_copy(label, sizeof(label), cfg->android_label);
            } else if (distro_label != NULL) {
                bd_copy(label, sizeof(label), distro_label);
            } else if (cfg->title[0] != '\0') {
                bd_copy(label, sizeof(label), cfg->title);
            } else {
                bd_copy(label, sizeof(label), "Linux");
            }
            if (!bd_ci_contains(label, "via GRUB"))
                bd_cat(label, sizeof(label), " (via GRUB/shim)");
            bd_entry_init(&e, cfg->fs_index, fallback, label, vendor,
                          cfg->is_android ? BD_KIND_ANDROID
                                          : BD_KIND_LINUX_GRUB_FALLBACK,
                          BD_ACTION_CHAINLOAD, 0, 1);
            { int idx = bd_commit_entry(r, &e); if (idx >= 0 && bd_bls_default_matches(r, cfg)) r->entries[idx].default_candidate = 2; }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Specific-evidence detectors.                                        */
/* ------------------------------------------------------------------ */

static void bd_entries_special(bd_result_t *r)
{
    int fs_list[64];
    int fs_count = bd_collect_fs(r, fs_list, 64);
    int f;
    int i;

    for (f = 0; f < fs_count; f++) {
        int fs = fs_list[f];
        char best[BD_PATH_MAX];
        char best_vendor[BD_VENDOR_MAX];
        int best_score;
        bd_entry_t e;

        /* LiberNT: one entry per filesystem, never Windows. Prefer a
         * boot manager over winload.efi. */
        best[0] = '\0';
        best_vendor[0] = '\0';
        best_score = -1;
        for (i = 0; i < r->file_count; i++) {
            char vendor[BD_VENDOR_MAX];
            const char *base;
            int score;
            if (r->files[i].fs_index != fs ||
                !bd_has_efi_suffix(r->files[i].path) ||
                bd_is_excluded(r, fs, r->files[i].path))
                continue;
            if (!bd_vendor_of(r->files[i].path, vendor, sizeof(vendor)) ||
                !bd_vendor_is_libernt(vendor))
                continue;
            base = bd_basename(r->files[i].path);
            if (bd_ci_starts(base, "bootmgr") ||
                bd_ci_starts(base, "bootmgfw"))
                score = 3;
            else if (bd_is_boot_fallback_name(base))
                score = 2;
            else if (bd_ci_equal(base, "winload.efi"))
                score = 0;
            else
                score = 1;
            if (score > best_score) {
                best_score = score;
                bd_copy(best, sizeof(best), r->files[i].path);
                bd_copy(best_vendor, sizeof(best_vendor), vendor);
            }
        }
        if (best[0] != '\0') {
            bd_entry_init(&e, fs, best, "LiberNT", best_vendor,
                          BD_KIND_LIBERNT, BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
        }

        /* macOS with OpenCore. Drivers/Tools/Bootstrap never listed;
         * the same-ESP BOOT bootstrap is deduped in the last pass. */
        for (i = 0; i < r->file_count; i++) {
            if (r->files[i].fs_index != fs)
                continue;
            if (bd_ci_equal(r->files[i].path, "\\EFI\\OC\\OpenCore.efi")) {
                int has_config = bd_file_exists(r, fs,
                                                "\\EFI\\OC\\config.plist");
                bd_entry_init(&e, fs, r->files[i].path,
                              has_config ? "macOS (OpenCore)" : "OpenCore",
                              "OC", BD_KIND_MACOS_OPENCORE,
                              BD_ACTION_CHAINLOAD, 0, 1);
                bd_commit_entry(r, &e);
            }
            if (bd_ci_equal(r->files[i].path,
                            "\\System\\Library\\CoreServices\\boot.efi")) {
                bd_entry_init(&e, fs, r->files[i].path, "macOS", "Apple",
                              BD_KIND_MACOS, BD_ACTION_CHAINLOAD, 0, 1);
                bd_commit_entry(r, &e);
            }
        }

        /* Windows Boot Manager: bootmgfw.efi under Microsoft. */
        for (i = 0; i < r->file_count; i++) {
            char vendor[BD_VENDOR_MAX];
            if (r->files[i].fs_index != fs)
                continue;
            if (!bd_ci_equal(bd_basename(r->files[i].path), "bootmgfw.efi"))
                continue;
            if (!bd_vendor_of(r->files[i].path, vendor, sizeof(vendor)) ||
                !bd_ci_equal(vendor, "microsoft"))
                continue;
            bd_entry_init(&e, fs, r->files[i].path, "Windows Boot Manager",
                          vendor, BD_KIND_WINDOWS, BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
            break;
        }

        /* Haiku: haiku_loader.efi anywhere, or any .efi under HAIKU. */
        best[0] = '\0';
        best_vendor[0] = '\0';
        best_score = -1;
        for (i = 0; i < r->file_count; i++) {
            char vendor[BD_VENDOR_MAX];
            int score = -1;
            if (r->files[i].fs_index != fs ||
                !bd_has_efi_suffix(r->files[i].path) ||
                bd_is_excluded(r, fs, r->files[i].path))
                continue;
            if (bd_ci_equal(bd_basename(r->files[i].path),
                            "haiku_loader.efi"))
                score = 2;
            else if (bd_vendor_of(r->files[i].path, vendor,
                                  sizeof(vendor)) &&
                     bd_ci_equal(vendor, "haiku"))
                score = 1;
            if (score > best_score) {
                best_score = score;
                bd_copy(best, sizeof(best), r->files[i].path);
                if (bd_vendor_of(r->files[i].path, vendor, sizeof(vendor)))
                    bd_copy(best_vendor, sizeof(best_vendor), vendor);
                else
                    best_vendor[0] = '\0';
            }
        }
        if (best[0] != '\0') {
            bd_entry_init(&e, fs, best, "Haiku", best_vendor, BD_KIND_HAIKU,
                          BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
        }
    }

    /* Per-file detectors. */
    for (i = 0; i < r->file_count; i++) {
        const char *path = r->files[i].path;
        const char *base = bd_basename(path);
        char vendor[BD_VENDOR_MAX];
        bd_entry_t e;
        if (bd_is_excluded(r, r->files[i].fs_index, path))
            continue;
        if (!bd_vendor_of(path, vendor, sizeof(vendor)))
            vendor[0] = '\0';

        if (bd_has_efi_suffix(path) && bd_ci_contains(path, "fisix")) {
            char label[BD_LABEL_MAX];
            char stem[BD_LABEL_MAX];
            bd_stem(stem, sizeof(stem), path);
            if (bd_ci_equal(stem, "bootx64") || bd_ci_equal(stem, "bootia32") ||
                bd_ci_contains(stem, "fisix"))
                bd_copy(label, sizeof(label), "FisixOS");
            else {
                bd_copy(label, sizeof(label), "FisixOS (");
                bd_cat(label, sizeof(label), stem);
                bd_cat(label, sizeof(label), ")");
            }
            bd_entry_init(&e, r->files[i].fs_index, path, label, vendor,
                          BD_KIND_FISIXOS, BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
            continue;
        }
        if (bd_ci_equal(base, "systemd-bootx64.efi") ||
            bd_ci_equal(base, "systemd-bootia32.efi") ||
            bd_ci_equal(base, "systemd-boot.efi")) {
            bd_entry_init(&e, r->files[i].fs_index, path, "systemd-boot",
                          vendor, BD_KIND_SYSTEMD_BOOT,
                          BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
            continue;
        }
        if (bd_ci_equal(base, "refind_x64.efi") ||
            bd_ci_equal(base, "refind_ia32.efi") ||
            bd_ci_equal(base, "refind.efi")) {
            bd_entry_init(&e, r->files[i].fs_index, path, "rEFInd", vendor,
                          BD_KIND_REFIND, BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
            continue;
        }
        /* Unified Kernel Images: \EFI\Linux\*.efi boot directly. */
        if (bd_has_efi_suffix(path) && bd_ci_equal(vendor, "linux")) {
            char label[BD_LABEL_MAX];
            if (bd_entry_path_exists(r, r->files[i].fs_index, path))
                continue;
            {
                const char *uki_key = "";
                bd_stem(label, sizeof(label), path);
                /* A UKI named for its distro suppresses that distro's
                 * GRUB/shim entry; the loader becomes its fallback. */
                if (bd_infer_distro(label, &uki_key) != NULL &&
                    uki_key[0] != '\0')
                    bd_copy(vendor, sizeof(vendor), uki_key);
            }
            bd_cat(label, sizeof(label), " (direct)");
            bd_entry_init(&e, r->files[i].fs_index, path, label, vendor,
                          BD_KIND_LINUX_DIRECT, BD_ACTION_LINUX_DIRECT, 0, 1);
            bd_commit_entry(r, &e);
            continue;
        }
    }

    /* Android-x86: \EFI\Android\ loader, or android.cfg evidence
     * pointing at the GRUB/BOOT loader on the same filesystem. */
    for (f = 0; f < fs_count; f++) {
        int fs = fs_list[f];
        char loader[BD_PATH_MAX];
        char label[BD_LABEL_MAX];
        bd_entry_t e;
        int has_android_cfg = 0;
        if (bd_has_kind_on_fs(r, fs, BD_KIND_ANDROID))
            continue;
        bd_copy(label, sizeof(label), "Android-x86");
        for (i = 0; i < r->config_count; i++) {
            if (r->configs[i].fs_index == fs && r->configs[i].is_android &&
                r->configs[i].android_label[0] != '\0')
                bd_copy(label, sizeof(label), r->configs[i].android_label);
        }
        loader[0] = '\0';
        for (i = 0; i < r->file_count; i++) {
            char vendor[BD_VENDOR_MAX];
            if (r->files[i].fs_index != fs)
                continue;
            if (bd_ci_equal(bd_basename(r->files[i].path), "android.cfg"))
                has_android_cfg = 1;
            if (bd_has_efi_suffix(r->files[i].path) &&
                bd_vendor_of(r->files[i].path, vendor, sizeof(vendor)) &&
                bd_ci_equal(vendor, "android") && loader[0] == '\0')
                bd_copy(loader, sizeof(loader), r->files[i].path);
        }
        if (loader[0] == '\0' && has_android_cfg) {
            if (!bd_choose_grub_shim(r, fs, NULL, loader, sizeof(loader)))
                bd_find_basename(r, fs, "bootx64.efi", loader,
                                 sizeof(loader));
        }
        if (loader[0] != '\0') {
            char vendor[BD_VENDOR_MAX];
            if (!bd_vendor_of(loader, vendor, sizeof(vendor)))
                bd_copy(vendor, sizeof(vendor), "Android");
            bd_entry_init(&e, fs, loader, label, vendor, BD_KIND_ANDROID,
                          BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
        }
    }

    /* Standalone EFISTUB kernels on a SimpleFileSystem. */
    for (i = 0; i < r->file_count; i++) {
        const char *path = r->files[i].path;
        const char *base = bd_basename(path);
        char vendor[BD_VENDOR_MAX];
        char label[BD_LABEL_MAX];
        char fallback[BD_PATH_MAX];
        const char *os_label;
        int is_linux = 0;
        bd_entry_t e;
        if (!bd_is_kernel_name(base))
            continue;
        if (bd_is_excluded(r, r->files[i].fs_index, path))
            continue;
        if (bd_entry_path_exists(r, r->files[i].fs_index, path))
            continue;
        if (!bd_vendor_of(path, vendor, sizeof(vendor)))
            vendor[0] = '\0';
        if (bd_ci_equal(vendor, "linux") || bd_ci_equal(vendor, "microsoft") ||
            bd_ci_equal(vendor, "oc") || bd_vendor_is_libernt(vendor) ||
            bd_ci_equal(vendor, "haiku"))
            continue;
        os_label = bd_os_label_for_vendor(vendor, &is_linux);
        if (os_label != NULL) {
            bd_copy(label, sizeof(label), os_label);
        } else if (bd_ci_equal(base, "vmlinuz-linux") ||
                   bd_ci_starts(base, "vmlinuz-linux")) {
            bd_copy(label, sizeof(label), "Arch Linux");
            if (vendor[0] == '\0')
                bd_copy(vendor, sizeof(vendor), "arch");
        } else {
            bd_copy(label, sizeof(label), "Linux");
        }
        bd_cat(label, sizeof(label), " (direct)");
        bd_entry_init(&e, r->files[i].fs_index, path, label, vendor,
                      BD_KIND_LINUX_DIRECT, BD_ACTION_LINUX_DIRECT, 0, 1);
        bd_pair_initrds(r, &e);
        fallback[0] = '\0';
        if (bd_choose_grub_shim(r, r->files[i].fs_index, vendor, fallback,
                                sizeof(fallback)) ||
            bd_choose_grub_shim(r, r->files[i].fs_index, NULL, fallback,
                                sizeof(fallback))) {
            if (!bd_ci_equal(fallback, path))
                bd_copy(e.fallback_path, BD_PATH_MAX, fallback);
        }
        bd_commit_entry(r, &e);
    }
}

/* ------------------------------------------------------------------ */
/* Vendor-folder classification.                                       */
/* ------------------------------------------------------------------ */

static int bd_vendor_handled_elsewhere(const char *vendor)
{
    return bd_ci_equal(vendor, "microsoft") || bd_ci_equal(vendor, "oc") ||
           bd_ci_equal(vendor, "haiku") || bd_vendor_is_libernt(vendor) ||
           bd_ci_equal(vendor, "linux") || bd_ci_equal(vendor, "boot") ||
           bd_ci_equal(vendor, "fisixos") || bd_ci_equal(vendor, "systemd") ||
           bd_ci_equal(vendor, "refind") || bd_ci_equal(vendor, "android");
}

static void bd_entries_vendor_groups(bd_result_t *r)
{
    int i;
    int j;
    for (i = 0; i < r->file_count; i++) {
        char vendor[BD_VENDOR_MAX];
        int fs;
        int already_grouped = 0;
        const char *os_label;
        const char *fw_label;
        int is_linux = 0;

        fs = r->files[i].fs_index;
        if (!bd_vendor_of(r->files[i].path, vendor, sizeof(vendor)))
            continue;
        if (bd_vendor_handled_elsewhere(vendor))
            continue;
        /* Process each (fs, vendor) group once. */
        for (j = 0; j < i; j++) {
            char v2[BD_VENDOR_MAX];
            if (r->files[j].fs_index == fs &&
                bd_vendor_of(r->files[j].path, v2, sizeof(v2)) &&
                bd_ci_equal(v2, vendor))
                already_grouped = 1;
        }
        if (already_grouped)
            continue;

        if (bd_ci_equal(vendor, "apple")) {
            /* Apple/macOS firmware entry; never the auto-boot default. */
            for (j = 0; j < r->file_count; j++) {
                char v2[BD_VENDOR_MAX];
                bd_entry_t e;
                if (r->files[j].fs_index != fs ||
                    !bd_has_efi_suffix(r->files[j].path) ||
                    bd_is_excluded(r, fs, r->files[j].path))
                    continue;
                if (!bd_vendor_of(r->files[j].path, v2, sizeof(v2)) ||
                    !bd_ci_equal(v2, vendor))
                    continue;
                bd_entry_init(&e, fs, r->files[j].path,
                              "Apple/macOS firmware", vendor, BD_KIND_MACOS,
                              BD_ACTION_CHAINLOAD, 0, 0);
                bd_commit_entry(r, &e);
                break;
            }
            continue;
        }

        fw_label = bd_firmware_label_for_vendor(vendor);
        if (fw_label != NULL) {
            /* OEM folder: each .efi tool is firmware/diagnostics,
             * grouped after OSes and never the default. A folder with
             * no .efi (Dell BIOS recovery .rcv files, logs) yields no
             * entry at all, only a vendor_folders diagnostic. */
            for (j = 0; j < r->file_count; j++) {
                char v2[BD_VENDOR_MAX];
                char label[BD_LABEL_MAX];
                bd_entry_t e;
                if (r->files[j].fs_index != fs ||
                    !bd_has_efi_suffix(r->files[j].path) ||
                    bd_is_excluded(r, fs, r->files[j].path))
                    continue;
                if (!bd_vendor_of(r->files[j].path, v2, sizeof(v2)) ||
                    !bd_ci_equal(v2, vendor))
                    continue;
                bd_copy(label, sizeof(label), fw_label);
                bd_cat(label, sizeof(label), " firmware/diagnostics");
                bd_entry_init(&e, fs, r->files[j].path, label, vendor,
                              BD_KIND_FIRMWARE, BD_ACTION_CHAINLOAD, 1, 0);
                bd_commit_entry(r, &e);
            }
            continue;
        }

        os_label = bd_os_label_for_vendor(vendor, &is_linux);
        if (os_label != NULL) {
            char loader[BD_PATH_MAX];
            int have_loader = 0;
            int k;
            /* If a direct (or fallback) entry for this distro already
             * exists, the menu shows that one entry; record the
             * GRUB/shim path as its fallback instead of duplicating. */
            for (k = 0; k < r->count; k++) {
                if (r->entries[k].fs_index == fs &&
                    bd_same_distro(r->entries[k].vendor, vendor)) {
                    char fb[BD_PATH_MAX];
                    if (r->entries[k].action == BD_ACTION_LINUX_DIRECT &&
                        r->entries[k].fallback_path[0] == '\0' &&
                        bd_choose_grub_shim(r, fs, vendor, fb, sizeof(fb)))
                        bd_copy(r->entries[k].fallback_path, BD_PATH_MAX, fb);
                    have_loader = -1;
                }
            }
            if (have_loader == -1)
                continue;
            loader[0] = '\0';
            if (bd_choose_grub_shim(r, fs, vendor, loader, sizeof(loader))) {
                have_loader = 1;
            } else {
                for (j = 0; j < r->file_count; j++) {
                    char v2[BD_VENDOR_MAX];
                    const char *base;
                    if (r->files[j].fs_index != fs ||
                        !bd_has_efi_suffix(r->files[j].path) ||
                        bd_is_excluded(r, fs, r->files[j].path))
                        continue;
                    if (!bd_vendor_of(r->files[j].path, v2, sizeof(v2)) ||
                        !bd_ci_equal(v2, vendor))
                        continue;
                    base = bd_basename(r->files[j].path);
                    if (bd_is_companion(base) || bd_is_kernel_name(base))
                        continue;
                    bd_copy(loader, sizeof(loader), r->files[j].path);
                    have_loader = 1;
                    break;
                }
            }
            if (have_loader == 1) {
                char label[BD_LABEL_MAX];
                const char *base = bd_basename(loader);
                bd_entry_t e;
                bd_copy(label, sizeof(label), os_label);
                if (is_linux && (bd_is_grub_name(base) ||
                                 bd_is_shim_name(base))) {
                    bd_cat(label, sizeof(label), " (via GRUB/shim)");
                    bd_entry_init(&e, fs, loader, label, vendor,
                                  BD_KIND_LINUX_GRUB_FALLBACK,
                                  BD_ACTION_CHAINLOAD, 0, 1);
                } else {
                    bd_entry_init(&e, fs, loader, label, vendor,
                                  BD_KIND_VENDOR_OS, BD_ACTION_CHAINLOAD, 0,
                                  1);
                }
                bd_commit_entry(r, &e);
            }
            continue;
        }

        /* Unknown vendor folder: label by the folder name itself,
         * preserving its capitalization, e.g. \EFI\FoobarOS\loader.efi
         * shows as "FoobarOS". A shim/GRUB pair collapses to one. */
        {
            char grub_shim[BD_PATH_MAX];
            int have_grub_shim =
                bd_choose_grub_shim(r, fs, vendor, grub_shim,
                                    sizeof(grub_shim));
            int grub_shim_done = 0;
            for (j = 0; j < r->file_count; j++) {
                char v2[BD_VENDOR_MAX];
                const char *base;
                bd_entry_t e;
                if (r->files[j].fs_index != fs ||
                    !bd_has_efi_suffix(r->files[j].path) ||
                    bd_is_excluded(r, fs, r->files[j].path))
                    continue;
                if (!bd_vendor_of(r->files[j].path, v2, sizeof(v2)) ||
                    !bd_ci_equal(v2, vendor))
                    continue;
                base = bd_basename(r->files[j].path);
                if (bd_is_companion(base) || bd_is_kernel_name(base))
                    continue;
                if (bd_is_grub_name(base) || bd_is_shim_name(base)) {
                    if (grub_shim_done || !have_grub_shim)
                        continue;
                    grub_shim_done = 1;
                    bd_entry_init(&e, fs, grub_shim, vendor, vendor,
                                  BD_KIND_VENDOR_OS, BD_ACTION_CHAINLOAD, 0,
                                  1);
                    bd_commit_entry(r, &e);
                    continue;
                }
                bd_entry_init(&e, fs, r->files[j].path, vendor, vendor,
                              BD_KIND_VENDOR_OS, BD_ACTION_CHAINLOAD, 0, 1);
                bd_commit_entry(r, &e);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Remaining .efi files: \EFI\BOOT fallback and vendor-less files.     */
/* ------------------------------------------------------------------ */

static void bd_entries_remaining(bd_result_t *r)
{
    int i;
    for (i = 0; i < r->file_count; i++) {
        const char *path = r->files[i].path;
        const char *base = bd_basename(path);
        char vendor[BD_VENDOR_MAX];
        int fs = r->files[i].fs_index;
        bd_entry_t e;
        if (!bd_has_efi_suffix(path))
            continue;
        if (bd_is_excluded(r, fs, path))
            continue;
        if (bd_entry_path_exists(r, fs, path))
            continue;
        if (bd_is_companion(base) || bd_is_kernel_name(base))
            continue;
        if (!bd_vendor_of(path, vendor, sizeof(vendor)))
            vendor[0] = '\0';
        /* Anything with a real vendor folder was classified above
         * (companions and excluded tools intentionally dropped). */
        if (vendor[0] != '\0' && !bd_ci_equal(vendor, "boot"))
            continue;
        /* OpenCore's BOOT bootstrap and Android's BOOT/GRUB copy are
         * not separate entries. */
        if (bd_ci_equal(vendor, "boot") &&
            bd_has_kind_on_fs(r, fs, BD_KIND_MACOS_OPENCORE))
            continue;
        if (bd_ci_equal(vendor, "boot") &&
            bd_has_kind_on_fs(r, fs, BD_KIND_ANDROID) &&
            bd_is_boot_fallback_name(base))
            continue;
        if (bd_ci_contains(path, "\\OC\\Drivers\\") ||
            bd_ci_contains(path, "\\OC\\Tools\\"))
            continue;

        if (bd_is_grub_name(base) || bd_is_shim_name(base)) {
            bd_entry_init(&e, fs, path, "GRUB", vendor, BD_KIND_GRUB,
                          BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
        } else if (bd_ci_equal(base, "bootmgfw.efi")) {
            bd_entry_init(&e, fs, path, "Windows Boot Manager", vendor,
                          BD_KIND_WINDOWS, BD_ACTION_CHAINLOAD, 0, 1);
            bd_commit_entry(r, &e);
        } else if (bd_is_boot_fallback_name(base)) {
            int hint = bd_signature_hint(r, fs, path);
            if (hint == BD_KIND_HAIKU) {
                bd_entry_init(&e, fs, path, "Haiku", vendor, BD_KIND_HAIKU,
                              BD_ACTION_CHAINLOAD, 0, 1);
            } else if (hint == BD_KIND_MACOS_OPENCORE) {
                bd_entry_init(&e, fs, path, "macOS (OpenCore)", vendor,
                              BD_KIND_MACOS_OPENCORE, BD_ACTION_CHAINLOAD, 0,
                              1);
            } else if (hint == BD_KIND_ANDROID) {
                bd_entry_init(&e, fs, path, "Android-x86", vendor,
                              BD_KIND_ANDROID, BD_ACTION_CHAINLOAD, 0, 1);
            } else if (hint == BD_KIND_GRUB) {
                bd_entry_init(&e, fs, path, "GRUB", vendor, BD_KIND_GRUB,
                              BD_ACTION_CHAINLOAD, 0, 1);
            } else {
                /* A bare BOOTX64.EFI with no evidence stays unknown;
                 * it is never guessed to be Haiku or anything else. */
                bd_entry_init(&e, fs, path, "Unknown EFI app", vendor,
                              BD_KIND_UNKNOWN, BD_ACTION_CHAINLOAD, 0, 0);
            }
            bd_commit_entry(r, &e);
        } else {
            bd_entry_init(&e, fs, path, "Unknown EFI app", vendor,
                          BD_KIND_UNKNOWN, BD_ACTION_CHAINLOAD, 0, 0);
            bd_commit_entry(r, &e);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Finalize: classify, mark BLS default, sort.                         */
/* ------------------------------------------------------------------ */

static int bd_kind_priority(int kind)
{
    switch (kind) {
    case BD_KIND_FISIXOS: return 0;
    case BD_KIND_WINDOWS: return 1;
    case BD_KIND_LINUX_DIRECT: return 2;
    case BD_KIND_MACOS_OPENCORE: return 3;
    case BD_KIND_MACOS: return 4;
    case BD_KIND_HAIKU: return 5;
    case BD_KIND_ANDROID: return 6;
    case BD_KIND_LIBERNT: return 7;
    case BD_KIND_VENDOR_OS: return 8;
    case BD_KIND_LINUX_GRUB_FALLBACK: return 9;
    case BD_KIND_SYSTEMD_BOOT: return 10;
    case BD_KIND_REFIND: return 11;
    case BD_KIND_GRUB: return 12;
    case BD_KIND_UNKNOWN: return 13;
    case BD_KIND_FIRMWARE: return 14;
    default: return 15;
    }
}

static int bd_entry_before(const bd_entry_t *a, const bd_entry_t *b)
{
    int pa;
    int pb;
    size_t i;
    if (a->group != b->group)
        return a->group < b->group;
    if ((a->default_candidate >= 2) != (b->default_candidate >= 2))
        return a->default_candidate >= 2;
    pa = bd_kind_priority(a->kind);
    pb = bd_kind_priority(b->kind);
    if (pa != pb)
        return pa < pb;
    for (i = 0; a->label[i] != '\0' && b->label[i] != '\0'; i++) {
        char ca = bd_lower(a->label[i]);
        char cb = bd_lower(b->label[i]);
        if (ca != cb)
            return ca < cb;
    }
    return bd_len(a->label) < bd_len(b->label);
}

void bd_finalize(bd_result_t *r)
{
    int i;
    int j;
    if (r == NULL)
        return;
    r->count = 0;
    bd_entries_from_configs(r);
    bd_entries_special(r);
    bd_entries_vendor_groups(r);
    bd_entries_remaining(r);

    /* BLS loader.conf default: match by entry filename or label. */
    if (r->bls_default[0] != '\0') {
        char stem[BD_LABEL_MAX];
        size_t k;
        bd_stem(stem, sizeof(stem), r->bls_default);
        for (k = 0; stem[k] != '\0'; k++) {
            if (stem[k] == '*')
                stem[k] = '\0';
        }
        for (i = 0; i < r->count; i++) {
            if (r->entries[i].group != 0)
                continue;
            if (bd_ci_contains(r->entries[i].path, stem) ||
                bd_ci_contains(r->entries[i].label, stem) ||
                bd_ci_equal(r->entries[i].label, r->bls_default))
                r->entries[i].default_candidate = 2;
        }
    }
    for (i = 0; i < r->count; i++) {
        if (r->entries[i].group == 1 ||
            r->entries[i].kind == BD_KIND_UNKNOWN ||
            r->entries[i].kind == BD_KIND_FIRMWARE)
            r->entries[i].default_candidate = 0;
    }
    /* Insertion sort: entry counts are small. */
    for (i = 1; i < r->count; i++) {
        bd_entry_t tmp = r->entries[i];
        j = i - 1;
        while (j >= 0 && bd_entry_before(&tmp, &r->entries[j])) {
            r->entries[j + 1] = r->entries[j];
            j--;
        }
        r->entries[j + 1] = tmp;
    }
}

const char *bd_kind_name(int kind)
{
    switch (kind) {
    case BD_KIND_UNKNOWN: return "unknown";
    case BD_KIND_WINDOWS: return "windows";
    case BD_KIND_LINUX_DIRECT: return "linux-direct";
    case BD_KIND_LINUX_GRUB_FALLBACK: return "linux-grub-fallback";
    case BD_KIND_GRUB: return "grub";
    case BD_KIND_SYSTEMD_BOOT: return "systemd-boot";
    case BD_KIND_REFIND: return "refind";
    case BD_KIND_FISIXOS: return "fisixos";
    case BD_KIND_HAIKU: return "haiku";
    case BD_KIND_ANDROID: return "android";
    case BD_KIND_LIBERNT: return "libernt";
    case BD_KIND_MACOS_OPENCORE: return "macos-opencore";
    case BD_KIND_MACOS: return "macos";
    case BD_KIND_FIRMWARE: return "firmware";
    case BD_KIND_VENDOR_OS: return "vendor-os";
    default: return "unknown";
    }
}
