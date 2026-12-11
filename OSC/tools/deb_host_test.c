/* deb_host_test.c - host test for the FisixOS .deb support.
 *
 * Builds deb.c + deb_inflate.c + deb_xz.c + deb_zstd.c and the
 * vendored xz/zstd decoders on the host (with the host libc, so the
 * freestanding kernel code is exercised with real files).
 * Stubs proc_run_fse() (records the call) and relies on the
 * checked-in empty deb_embedded table.
 *
 * Build from OSC/:
 *   gcc -O1 -g -Ikernel/drivers -Ikernel -Iboot tools/deb_host_test.c \
 *       kernel/drivers/deb.c kernel/drivers/deb_inflate.c \
 *       kernel/drivers/deb_xz.c kernel/drivers/deb_zstd.c \
 *       kernel/drivers/deb_embedded.c kernel/drivers/fat.c \
 *       kernel/drivers/xz/xz_crc32.c kernel/drivers/xz/xz_crc64.c \
 *       kernel/drivers/xz/xz_dec_stream.c \
 *       kernel/drivers/xz/xz_dec_lzma2.c kernel/drivers/xz/xz_dec_bcj.c \
 *       kernel/drivers/zstd/zstddeclib.c \
 *       -o /tmp/deb_host_test
 * Run:
 *   /tmp/deb_host_test [test-fisixapp.deb] [hello-gz.deb]
 *       [hello.deb] [hello-zst.deb] [sha256check.tar.xz] [big19.tar.zst]
 *       [x11-apps-gz.deb]
 *   Defaults: tools/test-fisixapp.deb, tools/hello-gz.deb (repacked
 *   from tools/hello_2.10-5_amd64.deb with tools/deb_repack_gz.py),
 *   tools/hello_2.10-5_amd64.deb (the real Debian hello, xz tars),
 *   tools/hello-zst.deb (same hello repacked to zstd level 3 with
 *   tools/deb_repack_zst.py), tools/sha256check.tar.xz (hello's
 *   data.tar compressed with xz --check=sha256), tools/big19.tar.zst
 *   (10 MiB of zeros at zstd -19: 8 MiB window).
 *
 * Checks (each prints PASS/FAIL, exit code is the failure count):
 *  1. gunzip: the control.tar.gz member of the test .deb inflates
 *     to a tar starting with the control file.
 *  2. install test .deb: control fields parsed (fisixapp 1.0 amd64,
 *     Depends libc6), 4 files staged.
 *  3. README.txt extracted byte-identical to the original.
 *  4. .fse in the .deb runs via the proc_run_fse stub (returns 0).
 *  5. static Linux ELF: classified STATIC, deb_elf_load succeeds,
 *     entry point non-zero, segments copied, initial stack has
 *     argc=1 and a full auxv (AT_PAGESZ 4096, AT_ENTRY == entry,
 *     AT_PHNUM > 0, AT_NULL terminator); deb_run refuses it on
 *     the host (no ring-3 entry here; the real run is proven by
 *     tools/ring3_host_test.c + the QEMU boot self-test, see
 *     docs/RING3.md).
 *  6. decoder-level byte-identical: deb_gunzip of the gz hello's
 *     data.tar.gz is the reference tar; deb_xzunzip of the real xz
 *     hello's data.tar.xz and deb_zstdunzip of the zst hello's
 *     data.tar.zst both produce byte-identical tars. The xz/zstd
 *     decoder-state pool peaks are printed (sizing proof).
 *  7. real Debian hello, xz, installed directly (no repack):
 *     control fields, file count, /usr/bin/hello staged and
 *     classified DYNAMIC with the interpreter reason; deb_run
 *     refuses it. The hello binary bytes are saved for the
 *     cross-compression comparison in 8 and 9.
 *  8. same hello repacked to gz: installs, and /usr/bin/hello is
 *     byte-identical to the copy saved from the xz install.
 *  9. same hello repacked to zstd level 3: installs, and
 *     /usr/bin/hello is byte-identical to the xz copy.
 * 10. negative decoder cases: SHA-256-check xz stream is refused
 *     with DEB_XZ_UNSUPPORTED (-3); truncated xz fails; truncated
 *     zstd fails. Plus a positive window check: a zstd frame with
 *     an 8 MiB window (level 19) still decodes fine — one-shot
 *     decompression uses the output buffer as its window, so the
 *     window size never costs pool memory.
 * 11. deb_persist: fisixapp's staged files land on a fresh FAT32
 *     image (real fat.c), and README.txt reads back byte-identical.
 * 12. x11-apps (a bigger real Debian package, gz repack): installs,
 *     118 files, /usr/bin/xcalc staged and classified DYNAMIC with
 *     the X libraries named; deb_run refuses it.
 * 13. corrupt input: install fails with DEB_ERR_BAD_AR.
 * 14. remove: removing packages drops them from the registry and
 *     their files are no longer readable.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "deb.h"
#include "deb_inflate.h"
#include "deb_xz.h"
#include "deb_zstd.h"
#include "fat.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* ---- stubs for kernel-only functions deb.c calls ---- */
static int stub_fse_calls = 0;
static uint32_t stub_fse_len = 0;
int proc_run_fse(const uint8_t *file, uint32_t file_len)
{
    (void)file;
    stub_fse_calls++;
    stub_fse_len = file_len;
    return 0;
}

/* ring3_run_elf() (kernel/drivers/ring3.c) really runs an ELF
 * in ring 3 on hardware: page tables, iretq, Linux syscalls.
 * None of that can run on the host, so the test stubs it to an
 * honest host-only refusal: the ELF loads (deb_elf_load is tested
 * separately above) but there is no ring-3 entry on the host.
 * The real ring-3 run is proven by tools/ring3_host_test.c (the
 * loader + dispatcher against a simulated address space, replaying
 * the ELF's real syscall trace) and by the QEMU boot self-test
 * (docs/RING3.md). The stub keeps the entry point in the message
 * so the check below still names what would have run. */
int ring3_run_elf(const uint8_t *data, uint32_t len, const char *prog_path,
                  char *err, uint32_t err_cap)
{
    uint64_t entry = 0;
    (void)prog_path;
    if (data && len >= 32) {
        int i;
        for (i = 7; i >= 0; i--) entry = (entry << 8) | data[24 + i];
    }
    if (err && err_cap)
        snprintf(err, err_cap,
                 "static ELF loaded, entry 0x%llx: no ring-3 entry on the host (see docs/RING3.md for the hardware run)",
                 (unsigned long long)entry);
    return -1;
}

/* ---- helpers ---- */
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

/* Find an ar member by name prefix in a .deb buffer. */
static int ar_find(const uint8_t *deb, uint32_t len, const char *want,
                   const uint8_t **data, uint32_t *mlen)
{
    uint32_t pos = 8;
    if (len < 8 || memcmp(deb, "!<arch>\n", 8) != 0) return -1;
    while (pos + 60 <= len) {
        char name[17];
        uint32_t size = 0;
        int i;
        memcpy(name, deb + pos, 16);
        name[16] = 0;
        for (i = 0; i < 16 && name[i] != ' ' && name[i] != '/'; i++) ;
        name[i] = 0;
        {
            char sz[11];
            int j;
            memcpy(sz, deb + pos + 48, 10);
            sz[10] = 0;
            for (j = 0; sz[j] >= '0' && sz[j] <= '9'; j++)
                size = size * 10 + (uint32_t)(sz[j] - '0');
        }
        if (strncmp(name, want, strlen(want)) == 0) {
            *data = deb + pos + 60;
            *mlen = size;
            return 0;
        }
        pos += 60 + size;
        if (pos & 1) pos++;
    }
    return -1;
}

/* Verify one installed hello: control fields, file count, the hello
 * binary staged and classified DYNAMIC. Returns the file count, or
 * -1 on failure. If save is given, the hello binary bytes are
 * copied out (*save_len set) for the cross-compression comparison. */
static int check_hello_install(const char *label, uint8_t **save,
                               uint32_t *save_len)
{
    char err[256];
    deb_pkg_t pkg;
    const uint8_t *data;
    uint32_t len = 0;
    char why[192];
    deb_elf_kind_t kind;
    int r;
    r = deb_find("hello", &pkg);
    CHECK(r == DEB_OK, "%s: find hello in registry", label);
    if (r != DEB_OK) return -1;
    CHECK(strcmp(pkg.name, "hello") == 0, "%s: Package: hello", label);
    CHECK(strcmp(pkg.version, "2.10-5") == 0, "%s: Version: 2.10-5 (got '%s')", label, pkg.version);
    CHECK(strcmp(pkg.arch, "amd64") == 0, "%s: Architecture: amd64", label);
    CHECK(strstr(pkg.depends, "libc6") != 0, "%s: Depends contains libc6 ('%s')", label, pkg.depends);
    CHECK(strstr(pkg.description, "example package based on GNU hello") != 0,
          "%s: Description parsed ('%s')", label, pkg.description);
    r = deb_file_read("hello", "./usr/bin/hello", &data, &len);
    CHECK(r == DEB_OK, "%s: /usr/bin/hello staged (%u bytes)", label, len);
    if (r != DEB_OK) return -1;
    kind = deb_elf_classify(data, len, why, sizeof(why));
    CHECK(kind == DEB_ELF_DYNAMIC, "%s: hello classified DYNAMIC ('%s')", label, why);
    CHECK(strstr(why, "ld-linux") != 0, "%s: dynamic reason names the interpreter", label);
    r = deb_run("hello", "./usr/bin/hello", err, sizeof(err));
    CHECK(r == DEB_ERR_NOT_RUNNABLE,
          "%s: deb run dynamic hello refused: '%s'", label, err);
    if (save) {
        *save = (uint8_t *)malloc(len);
        if (*save) {
            memcpy(*save, data, len);
            *save_len = len;
        }
    }
    return pkg.file_count;
}

int main(int argc, char **argv)
{
    const char *test_deb = argc > 1 ? argv[1] : "tools/test-fisixapp.deb";
    const char *hello_gz = argc > 2 ? argv[2] : "tools/hello-gz.deb";
    const char *hello_xz = argc > 3 ? argv[3] : "tools/hello_2.10-5_amd64.deb";
    const char *hello_zst = argc > 4 ? argv[4] : "tools/hello-zst.deb";
    const char *sha256_xz = argc > 5 ? argv[5] : "tools/sha256check.tar.xz";
    const char *big19_zst = argc > 6 ? argv[6] : "tools/big19.tar.zst";
    const char *x11_gz = argc > 7 ? argv[7] : "tools/x11-apps-gz.deb";
    uint8_t *deb;
    uint32_t deb_len;
    char err[256];
    int r;

    printf("== deb host test ==\n");
    printf("test .deb: %s\nhello (gz): %s\nhello (xz): %s\nhello (zst): %s\n",
           test_deb, hello_gz, hello_xz, hello_zst);

    deb = read_file(test_deb, &deb_len);
    CHECK(deb != 0, "read test .deb (%s)", test_deb);
    if (!deb) { printf("%d checks, %d failures\n", checks, failures); return 1; }

    /* 1. gunzip the control tar directly. */
    {
        const uint8_t *gz;
        uint32_t gz_len;
        static uint8_t tar_out[65536];
        uint32_t out_len = 0;
        r = ar_find(deb, deb_len, "control.tar", &gz, &gz_len);
        CHECK(r == 0, "ar member control.tar.gz found");
        if (r == 0) {
            r = deb_gunzip(gz, gz_len, tar_out, sizeof(tar_out), &out_len);
            CHECK(r == 0 && out_len > 512, "gunzip control.tar.gz ok (%u bytes)", out_len);
            CHECK(out_len > 512 && memcmp(tar_out, "./control", 9) == 0,
                  "control tar starts with ./control entry");
        }
    }

    /* 2. Install the test .deb. */
    r = deb_install(deb, deb_len, err, sizeof(err));
    CHECK(r == DEB_OK, "install test .deb (r=%d err='%s')", r, err);
    CHECK(deb_count() == 1, "one package installed");
    {
        deb_pkg_t pkg;
        r = deb_find("fisixapp", &pkg);
        CHECK(r == DEB_OK, "find fisixapp in registry");
        if (r == DEB_OK) {
            CHECK(strcmp(pkg.name, "fisixapp") == 0, "Package: fisixapp");
            CHECK(strcmp(pkg.version, "1.0") == 0, "Version: 1.0");
            CHECK(strcmp(pkg.arch, "amd64") == 0, "Architecture: amd64");
            CHECK(strstr(pkg.depends, "libc6") != 0, "Depends contains libc6 ('%s')", pkg.depends);
            CHECK(pkg.file_count == 4, "4 files staged (got %d)", pkg.file_count);
        }
        {
            char info[512];
            r = deb_info("fisixapp", info, sizeof(info));
            CHECK(r == DEB_OK && strstr(info, "fisixapp 1.0 (amd64)") != 0,
                  "deb info: 'fisixapp 1.0 (amd64)'");
            printf("--- deb info ---\n%s---\n", info);
        }
    }

    /* 3. README byte-identical. */
    {
        const uint8_t *data;
        uint32_t len = 0;
        r = deb_file_read("fisixapp", "./usr/share/doc/fisixapp/README.txt", &data, &len);
        CHECK(r == DEB_OK && len == 22 && memcmp(data, "FISIXAPP TEST PACKAGE\n", 22) == 0,
              "README.txt byte-identical (%u bytes)", len);
        r = deb_file_read("fisixapp", "usr/share/doc/fisixapp/README.txt", &data, &len);
        CHECK(r == DEB_OK, "README readable without leading ./ too");
    }

    /* 4. .fse runs via the proc stub. */
    {
        stub_fse_calls = 0;
        r = deb_run("fisixapp", "./usr/bin/fisixapp.fse", err, sizeof(err));
        CHECK(r == 0 && stub_fse_calls == 1,
              "deb run .fse: proc_run_fse called, rc=0 (r=%d calls=%d)", r, stub_fse_calls);
    }

    /* 5. Static Linux ELF. */
    {
        const uint8_t *data;
        uint32_t len = 0;
        char why[192];
        deb_elf_kind_t kind;
        r = deb_file_read("fisixapp", "./usr/bin/static-hello", &data, &len);
        CHECK(r == DEB_OK, "static-hello staged");
        kind = deb_elf_classify(data, len, why, sizeof(why));
        CHECK(kind == DEB_ELF_STATIC, "static-hello classified STATIC ('%s')", why);
        if (kind == DEB_ELF_STATIC) {
            static uint8_t load_buf[1024 * 1024];
            deb_loaded_elf_t loaded;
            r = deb_elf_load(data, len, load_buf, sizeof(load_buf), &loaded, err, sizeof(err));
            CHECK(r == DEB_OK, "deb_elf_load static ELF ok (r=%d)", r);
            CHECK(loaded.entry != 0, "entry point 0x%llx", (unsigned long long)loaded.entry);
            CHECK(loaded.seg_count > 0, "%d PT_LOAD segments copied", loaded.seg_count);
            {
                /* Initial stack (top of load buffer): argc=1, then auxv. */
                uint64_t *sp = (uint64_t *)(uintptr_t)loaded.stack_top;
                int i, found_pagesz = 0, found_entry = 0, found_null = 0;
                uint64_t phnum = 0;
                CHECK(sp[0] == 1 && sp[1] == 0 && sp[2] == 0, "initial stack: argc=1, argv/envp NULL");
                for (i = 0; i < 11; i++) {
                    uint64_t type = sp[3 + i * 2], val = sp[4 + i * 2];
                    if (type == 6 && val == 4096) found_pagesz = 1;
                    if (type == 9 && val == loaded.entry) found_entry = 1;
                    if (type == 5) phnum = val;
                    if (type == 0 && val == 0) { found_null = 1; break; }
                }
                CHECK(found_pagesz, "auxv has AT_PAGESZ 4096");
                CHECK(found_entry, "auxv has AT_ENTRY == entry");
                CHECK(phnum > 0, "auxv has AT_PHNUM %llu", (unsigned long long)phnum);
                CHECK(found_null, "auxv ends with AT_NULL");
            }
        }
        r = deb_run("fisixapp", "./usr/bin/static-hello", err, sizeof(err));
        CHECK(r == DEB_ERR_NOT_RUNNABLE && strstr(err, "ring-3") != 0,
              "deb run static ELF refused honestly: '%s'", err);
    }

    /* 6. Decoder-level byte-identical: gunzip is the reference. */
    static uint8_t ref_tar[2u * 1024u * 1024u];
    static uint8_t xz_tar[2u * 1024u * 1024u];
    static uint8_t zst_tar[2u * 1024u * 1024u];
    uint32_t ref_len = 0, xz_len = 0, zst_len = 0;
    {
        uint8_t *gdeb, *xdeb, *zdeb;
        uint32_t glen, xlen, zlen;
        const uint8_t *m;
        uint32_t mlen;
        gdeb = read_file(hello_gz, &glen);
        CHECK(gdeb != 0, "read repacked hello .deb (%s)", hello_gz);
        xdeb = read_file(hello_xz, &xlen);
        CHECK(xdeb != 0, "read original xz hello .deb (%s)", hello_xz);
        zdeb = read_file(hello_zst, &zlen);
        CHECK(zdeb != 0, "read zstd hello .deb (%s)", hello_zst);
        if (gdeb && ar_find(gdeb, glen, "data.tar", &m, &mlen) == 0) {
            r = deb_gunzip(m, mlen, ref_tar, sizeof(ref_tar), &ref_len);
            CHECK(r == 0 && ref_len == 256000,
                  "gunzip data.tar.gz reference (%u bytes)", ref_len);
        } else {
            CHECK(0, "ar member data.tar.gz found");
        }
        if (xdeb && ar_find(xdeb, xlen, "data.tar", &m, &mlen) == 0) {
            r = deb_xzunzip(m, mlen, xz_tar, sizeof(xz_tar), &xz_len);
            CHECK(r == 0, "deb_xzunzip data.tar.xz ok (r=%d)", r);
            CHECK(xz_len == ref_len && memcmp(xz_tar, ref_tar, ref_len) == 0,
                  "xz data.tar byte-identical to gzip reference (%u bytes)", xz_len);
        } else {
            CHECK(0, "ar member data.tar.xz found");
        }
        if (zdeb && ar_find(zdeb, zlen, "data.tar", &m, &mlen) == 0) {
            r = deb_zstdunzip(m, mlen, zst_tar, sizeof(zst_tar), &zst_len);
            CHECK(r == 0, "deb_zstdunzip data.tar.zst ok (r=%d)", r);
            CHECK(zst_len == ref_len && memcmp(zst_tar, ref_tar, ref_len) == 0,
                  "zstd data.tar byte-identical to gzip reference (%u bytes)", zst_len);
        } else {
            CHECK(0, "ar member data.tar.zst found");
        }
        printf("decoder-state pool peaks: xz %u bytes, zstd %u bytes\n",
               deb_xz_alloc_peak(), deb_zstd_alloc_peak());
        free(gdeb); free(xdeb); free(zdeb);
    }

    /* 7. Real Debian hello, xz, installed directly (no repack). */
    uint8_t *hello_saved = 0;
    uint32_t hello_saved_len = 0;
    int hello_files_xz = -1, hello_files_gz = -1, hello_files_zst = -1;
    {
        uint8_t *xdeb;
        uint32_t xlen;
        xdeb = read_file(hello_xz, &xlen);
        CHECK(xdeb != 0, "read original xz hello .deb (%s)", hello_xz);
        if (xdeb) {
            r = deb_install(xdeb, xlen, err, sizeof(err));
            CHECK(r == DEB_OK, "install real xz hello .deb, no repack (r=%d err='%s')", r, err);
            CHECK(deb_count() == 2, "two packages installed");
            if (r == DEB_OK)
                hello_files_xz = check_hello_install("xz hello", &hello_saved, &hello_saved_len);
            CHECK(hello_saved != 0 && hello_saved_len > 0, "saved xz hello binary (%u bytes)", hello_saved_len);
            free(xdeb);
        }
    }

    /* 8. Same hello repacked to gz: hello binary byte-identical. */
    {
        uint8_t *hdeb;
        uint32_t hlen;
        const uint8_t *data;
        uint32_t len = 0;
        r = deb_remove("hello");
        CHECK(r == DEB_OK, "remove xz hello before gz install");
        hdeb = read_file(hello_gz, &hlen);
        CHECK(hdeb != 0, "read repacked hello .deb (%s)", hello_gz);
        if (hdeb) {
            r = deb_install(hdeb, hlen, err, sizeof(err));
            CHECK(r == DEB_OK, "install gz hello .deb (r=%d err='%s')", r, err);
            if (r == DEB_OK) {
                hello_files_gz = check_hello_install("gz hello", 0, 0);
                r = deb_file_read("hello", "./usr/bin/hello", &data, &len);
                CHECK(r == DEB_OK && len == hello_saved_len &&
                      memcmp(data, hello_saved, len) == 0,
                      "gz hello binary byte-identical to xz install (%u bytes)", len);
            }
            free(hdeb);
        }
    }

    /* 9. Same hello repacked to zstd level 3: byte-identical too. */
    {
        uint8_t *hdeb;
        uint32_t hlen;
        const uint8_t *data;
        uint32_t len = 0;
        r = deb_remove("hello");
        CHECK(r == DEB_OK, "remove gz hello before zst install");
        hdeb = read_file(hello_zst, &hlen);
        CHECK(hdeb != 0, "read zstd hello .deb (%s)", hello_zst);
        if (hdeb) {
            r = deb_install(hdeb, hlen, err, sizeof(err));
            CHECK(r == DEB_OK, "install zstd hello .deb, no repack (r=%d err='%s')", r, err);
            if (r == DEB_OK) {
                hello_files_zst = check_hello_install("zst hello", 0, 0);
                r = deb_file_read("hello", "./usr/bin/hello", &data, &len);
                CHECK(r == DEB_OK && len == hello_saved_len &&
                      memcmp(data, hello_saved, len) == 0,
                      "zst hello binary byte-identical to xz install (%u bytes)", len);
            }
            free(hdeb);
        }
    }
    CHECK(hello_files_xz > 0 && hello_files_xz == hello_files_gz &&
          hello_files_gz == hello_files_zst,
          "same file count across xz/gz/zst installs (%d files)",
          hello_files_xz);
    free(hello_saved);

    /* 10. Negative decoder cases. */
    {
        uint8_t *f;
        uint32_t flen;
        static uint8_t out[2u * 1024u * 1024u];
        uint32_t olen = 0;
        f = read_file(sha256_xz, &flen);
        CHECK(f != 0, "read SHA-256-check xz fixture (%s)", sha256_xz);
        if (f) {
            r = deb_xzunzip(f, flen, out, sizeof(out), &olen);
            CHECK(r == DEB_XZ_UNSUPPORTED,
                  "SHA-256-check xz refused UNSUPPORTED (r=%d)", r);
            free(f);
        }
        f = read_file(hello_xz, &flen);
        if (f) {
            const uint8_t *m;
            uint32_t mlen;
            if (ar_find(f, flen, "data.tar", &m, &mlen) == 0) {
                r = deb_xzunzip(m, 100, out, sizeof(out), &olen);
                CHECK(r == DEB_XZ_BAD, "truncated xz (100 bytes) fails BAD (r=%d)", r);
            } else {
                CHECK(0, "ar member data.tar.xz found for truncation test");
            }
            free(f);
        }
        f = read_file(big19_zst, &flen);
        CHECK(f != 0, "read 8 MiB-window zstd fixture (%s)", big19_zst);
        if (f) {
            /* 10 MiB output buffer: the content fits, so the only
             * question is whether the 8 MiB window matters. It
             * does not: one-shot decompression uses the output
             * buffer as its window. */
            static uint8_t big_out[10u * 1024u * 1024u + 4096u];
            r = deb_zstdunzip(f, flen, big_out, sizeof(big_out), &olen);
            CHECK(r == 0 && olen == 10485760,
                  "8 MiB-window zstd decodes fine (r=%d, %u bytes)", r, olen);
            free(f);
        }
        f = read_file(hello_zst, &flen);
        if (f) {
            const uint8_t *m;
            uint32_t mlen;
            if (ar_find(f, flen, "data.tar", &m, &mlen) == 0) {
                r = deb_zstdunzip(m, 20, out, sizeof(out), &olen);
                CHECK(r == DEB_ZSTD_BAD, "truncated zstd (20 bytes) fails BAD (r=%d)", r);
            } else {
                CHECK(0, "ar member data.tar.zst found for truncation test");
            }
            free(f);
        }
    }

    /* 11. deb_persist: fisixapp onto a fresh FAT32 image. */
    {
        /* FAT32 needs >= 65525 clusters; 40 MiB at 1 sector per
         * cluster clears that. */
        static uint8_t *img = 0;
        static const uint32_t img_len = 40u * 1024u * 1024u;
        img = (uint8_t *)malloc(img_len);
        CHECK(img != 0, "allocate 40 MiB FAT32 image");
        if (img) {
            uint8_t out[64];
            uint32_t olen = 0;
            r = fat_format_fat32(img, img_len, 1, "FISIX");
            CHECK(r == 0, "format FAT32 image (r=%d)", r);
            r = deb_persist("fisixapp", img, img_len, err, sizeof(err));
            CHECK(r == DEB_OK, "deb_persist fisixapp (r=%d err='%s')", r, err);
            CHECK(fat_exists(img, img_len, "USR/SHARE/DOC/FISIXAPP/README.TXT") == 1,
                  "README.TXT exists on the FAT image");
            CHECK(fat_file_size(img, img_len, "USR/SHARE/DOC/FISIXAPP/README.TXT") == 22,
                  "README.TXT size 22 on the FAT image");
            r = fat_read_file(img, img_len, "USR/SHARE/DOC/FISIXAPP/README.TXT",
                              out, sizeof(out), &olen);
            CHECK(r == 0 && olen == 22 &&
                  memcmp(out, "FISIXAPP TEST PACKAGE\n", 22) == 0,
                  "README.TXT reads back byte-identical from FAT (%u bytes)", olen);
            free(img);
        }
    }

    /* 12. x11-apps, a bigger real Debian package (gz repack). */
    {
        uint8_t *xdeb;
        uint32_t xlen;
        const uint8_t *data;
        uint32_t len = 0;
        char why[256];
        deb_elf_kind_t kind;
        xdeb = read_file(x11_gz, &xlen);
        CHECK(xdeb != 0, "read repacked x11-apps .deb (%s)", x11_gz);
        if (xdeb) {
            r = deb_install(xdeb, xlen, err, sizeof(err));
            CHECK(r == DEB_OK, "install real x11-apps .deb (r=%d err='%s')", r, err);
            {
                deb_pkg_t pkg;
                if (deb_find("x11-apps", &pkg) == DEB_OK) {
                    CHECK(strcmp(pkg.version, "7.7+9") == 0,
                          "x11-apps version 7.7+9 (got '%s')", pkg.version);
                    CHECK(pkg.file_count == 118,
                          "x11-apps staged 118 files (got %d)", pkg.file_count);
                } else {
                    CHECK(0, "find x11-apps in registry");
                }
            }
            r = deb_file_read("x11-apps", "./usr/bin/xcalc", &data, &len);
            CHECK(r == DEB_OK, "/usr/bin/xcalc staged (%u bytes)", len);
            if (r == DEB_OK) {
                kind = deb_elf_classify(data, len, why, sizeof(why));
                CHECK(kind == DEB_ELF_DYNAMIC, "xcalc classified DYNAMIC ('%s')", why);
                CHECK(strstr(why, "libXaw.so.7") != 0 && strstr(why, "libX11.so.6") != 0,
                      "xcalc dynamic reason names X libs ('%s')", why);
            }
            r = deb_run("x11-apps", "./usr/bin/xcalc", err, sizeof(err));
            CHECK(r == DEB_ERR_NOT_RUNNABLE,
                  "deb run xcalc refused: '%s'", err);
            free(xdeb);
        }
    }

    /* 13. Corrupt input. */
    {
        static const uint8_t junk[] = "this is not a deb file at all";
        r = deb_install(junk, sizeof(junk) - 1, err, sizeof(err));
        CHECK(r == DEB_ERR_BAD_AR, "corrupt input fails BAD_AR (r=%d)", r);
    }

    /* 14. Remove fisixapp, the zst hello, and x11-apps. */
    r = deb_remove("fisixapp");
    CHECK(r == DEB_OK, "remove fisixapp");
    CHECK(deb_count() == 2, "two packages left after remove");
    {
        const uint8_t *data;
        uint32_t len = 0;
        r = deb_file_read("fisixapp", "./usr/share/doc/fisixapp/README.txt", &data, &len);
        CHECK(r == DEB_ERR_NOT_FOUND, "removed package files no longer readable");
    }
    r = deb_remove("fisixapp");
    CHECK(r == DEB_ERR_NOT_FOUND, "removing twice fails NOT_FOUND");
    r = deb_remove("hello");
    CHECK(r == DEB_OK, "remove hello");
    CHECK(deb_count() == 1, "one package left after remove");
    r = deb_remove("hello");
    CHECK(r == DEB_ERR_NOT_FOUND, "removing hello twice fails NOT_FOUND");
    r = deb_remove("x11-apps");
    CHECK(r == DEB_OK, "remove x11-apps");
    CHECK(deb_count() == 0, "no packages left after remove");
    r = deb_remove("x11-apps");
    CHECK(r == DEB_ERR_NOT_FOUND, "removing x11-apps twice fails NOT_FOUND");

    free(deb);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
