/*
 * Flame — a compatibility layer that runs FisixOS .fse files
 * natively on macOS, Windows, and Linux (Debian / Mint / Ubuntu /
 * Kali, and any other x86-64 Linux).
 *
 * A .fse is a 64-byte FSE1 header + flat x86-64 code, linked to
 * run at 0x300000 with entry `int fse_main(fisix_api_t *api)`
 * (see boot/fse.h, API v3). Flame maps that code at 0x300000,
 * builds a host version of the API table — print to stdout,
 * keys from the real keyboard, sleep, clear screen, files on
 * the host disk, time from the host clock — and calls fse_main
 * exactly like the FisixOS loader terminal would.
 *
 * Platform notes (honest, read before you trust a platform):
 * - Linux (Debian/Mint/Ubuntu/Kali): native, host-tested here.
 * - macOS: native on Intel Macs. On Apple Silicon, .fse files
 *   are x86-64 code, so Flame itself runs under Rosetta 2 and
 *   the .fse runs inside it — that is still native execution
 *   through Rosetta, not a VM, but it is not ARM64-native.
 *   macOS has no MAP_FIXED_NOREPLACE; Flame uses plain MAP_FIXED.
 * - Windows: Flame must be built with MinGW-w64 gcc, NOT MSVC.
 *   Reason: .fse code uses the System V calling convention
 *   (first arg in RDI). Windows C code uses the Microsoft
 *   convention (first arg in RCX). MinGW gcc understands
 *   __attribute__((sysv_abi)), so Flame's API functions and the
 *   fse_main call are declared sysv_abi on Windows. MSVC has no
 *   such attribute, so an MSVC build would pass the API pointer
 *   in the wrong register and crash. See build.bat / README.md.
 * - Windows on ARM64 likewise needs x64 emulation for .fse code.
 *
 * Safety: a .fse's file calls are sandboxed to --root
 * (default: the current directory). Absolute paths and ".."
 * are rejected, so a .fse cannot delete files outside its root.
 * That is stricter than FisixOS, where the loader owns the disk
 * anyway — on your real computer, Flame should not hand a
 * .fse your whole home directory.
 *
 * Build:
 *   Linux / macOS:  ./build.sh            (gcc or clang)
 *   Windows:        build.bat             (MinGW-w64 gcc)
 * Usage:
 *   flame <file.fse> [--root DIR]
 *   flame --help
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>

#ifdef _WIN32
#  define FLAME_WINDOWS 1
#  include <windows.h>
#  include <conio.h>
#  include <direct.h>
#  include <io.h>
#else
#  define FLAME_WINDOWS 0
#  include <unistd.h>
#  include <fcntl.h>
#  include <termios.h>
#  include <poll.h>
#  include <signal.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <dirent.h>
#  include <errno.h>
#endif

/* ---- .fse header (boot/fse.h) ---- */
#define FLAME_FSE_MAGIC 0x31455346u
#define FLAME_FSE_VERSION 1
#define FLAME_FSE_API_VERSION 3
#define FLAME_FSE_LOAD_ADDRESS 0x300000ULL
#define FLAME_FSE_HEADER_SIZE 64
#define FLAME_FSE_MAX_CODE_SIZE (256 * 1024)

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t entry_offset;
    uint32_t code_size;
    uint32_t api_version;
    uint32_t reserved[11];
} flame_header_t;

/* On Windows + MinGW, sysv_abi makes these functions speak the
 * same calling convention as the .fse code. Everywhere else the
 * System V convention is already native, so the attribute is
 * a no-op for gcc/clang and is not defined for other compilers. */
#if FLAME_WINDOWS && defined(__GNUC__)
#  define FLAME_SYSV __attribute__((sysv_abi))
#else
#  define FLAME_SYSV
#endif

typedef struct flame_api flame_api_t;
typedef void (FLAME_SYSV *flame_print_fn)(const char *ascii_text);
typedef void (FLAME_SYSV *flame_print_u64_fn)(uint64_t value);
typedef void (FLAME_SYSV *flame_newline_fn)(void);
typedef int (FLAME_SYSV *flame_read_key_fn)(void);
typedef int (FLAME_SYSV *flame_file_read_fn)(const char *path, char *buf, unsigned int buf_size);
typedef int (FLAME_SYSV *flame_file_write_fn)(const char *path, const char *buf, unsigned int len);
typedef int (FLAME_SYSV *flame_dir_list_fn)(const char *path, char *buf, unsigned int buf_size);
typedef int (FLAME_SYSV *flame_file_delete_fn)(const char *path);
typedef int (FLAME_SYSV *flame_file_rename_fn)(const char *old_path, const char *new_path);
typedef int (FLAME_SYSV *flame_file_mkdir_fn)(const char *path);
typedef int (FLAME_SYSV *flame_file_exists_fn)(const char *path);
typedef int (FLAME_SYSV *flame_file_size_fn)(const char *path);
typedef void (FLAME_SYSV *flame_get_time_fn)(unsigned int *year, unsigned int *month, unsigned int *day,
                                             unsigned int *hour, unsigned int *minute, unsigned int *second);
typedef void (FLAME_SYSV *flame_clear_fn)(void);
typedef void (FLAME_SYSV *flame_sleep_fn)(unsigned int ms);
typedef int (FLAME_SYSV *flame_poll_key_fn)(void);

struct flame_api {
    flame_print_fn print;
    flame_print_u64_fn print_u64;
    flame_newline_fn print_newline;
    flame_read_key_fn read_key;
    flame_file_read_fn file_read;
    flame_file_write_fn file_write;
    flame_dir_list_fn dir_list;
    flame_file_delete_fn file_delete;
    flame_file_rename_fn file_rename;
    flame_file_mkdir_fn file_mkdir;
    flame_file_exists_fn file_exists;
    flame_file_size_fn file_size;
    flame_get_time_fn get_time;
    flame_clear_fn clear_screen;
    flame_sleep_fn sleep_ms;
    flame_poll_key_fn poll_key;
};

typedef int (FLAME_SYSV *flame_entry_t)(flame_api_t *api);

/* ---- sandbox root for file calls ---- */
static char g_root[4096] = ".";

/* Reject absolute paths and any ".." component, then join the
 * .fse's path onto the root. Returns 0 on success. */
static int flame_join_path(const char *path, char *out, size_t out_size) {
    if (!path || !path[0]) return -1;
    if (path[0] == '/' || path[0] == '\\') return -1;
    if (path[1] == ':' && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'))) return -1;
    /* ".." as a whole component, in either separator style. */
    const char *p = path;
    while (*p) {
        if ((p == path || p[-1] == '/' || p[-1] == '\\') &&
            p[0] == '.' && p[1] == '.' &&
            (p[2] == '/' || p[2] == '\\' || p[2] == '\0'))
            return -1;
        p++;
    }
    size_t rl = strlen(g_root);
    size_t pl = strlen(path);
    if (rl + 1 + pl + 1 > out_size) return -1;
    memcpy(out, g_root, rl);
    out[rl] = '/';
    memcpy(out + rl + 1, path, pl + 1);
    /* FisixOS paths may use backslashes; the host uses '/'. */
    for (char *c = out + rl + 1; *c; c++) if (*c == '\\') *c = '/';
    return 0;
}

/* ---- API implementations ---- */
static void FLAME_SYSV api_print(const char *s) {
    if (!s) return;
    fputs(s, stdout);
    fflush(stdout);
}

static void FLAME_SYSV api_print_u64(uint64_t v) {
    printf("%llu", (unsigned long long)v);
    fflush(stdout);
}

static void FLAME_SYSV api_newline(void) {
    putchar('\n');
    fflush(stdout);
}

#if !FLAME_WINDOWS
static struct termios g_saved_termios;
static bool g_termios_saved = false;

static void flame_restore_terminal(void) {
    if (g_termios_saved) tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_termios);
}

static void flame_make_raw(void) {
    if (!isatty(STDIN_FILENO)) return;
    if (tcgetattr(STDIN_FILENO, &g_saved_termios) != 0) return;
    g_termios_saved = true;
    struct termios raw = g_saved_termios;
    raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= ~(OPOST);
    raw.c_cflag |= CS8;
    raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    atexit(flame_restore_terminal);
}

static void flame_on_signal(int sig) {
    flame_restore_terminal();
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

static int FLAME_SYSV api_read_key(void) {
#if FLAME_WINDOWS
    int c = _getch();
    if (c == 0 || c == 224) { /* arrow / function key prefix: swallow the second byte, report Esc */
        _getch();
        return 27;
    }
    /* FisixOS apps check for 13 (Enter). A terminal sends 13 for
     * Enter in raw mode; a pipe sends 10. Translate 10 -> 13 so
     * scripted input works the same as the keyboard. */
    if (c == 10) return 13;
    return c;
#else
    unsigned char c;
    ssize_t n;
    do {
        n = read(STDIN_FILENO, &c, 1);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return -1;
    if (c == 10) return 13;
    return c;
#endif
}

static int FLAME_SYSV api_poll_key(void) {
#if FLAME_WINDOWS
    if (!_kbhit()) return -1;
    return api_read_key();
#else
    struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
    int r;
    do {
        r = poll(&pfd, 1, 0);
    } while (r < 0 && errno == EINTR);
    if (r <= 0 || !(pfd.revents & POLLIN)) return -1;
    return api_read_key();
#endif
}

static void FLAME_SYSV api_sleep_ms(unsigned int ms) {
#if FLAME_WINDOWS
    Sleep(ms);
#else
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

static void FLAME_SYSV api_clear_screen(void) {
#if FLAME_WINDOWS
    fputs("\x1b[2J\x1b[H", stdout);
#else
    fputs("\x1b[2J\x1b[H", stdout);
#endif
    fflush(stdout);
}

static void FLAME_SYSV api_get_time(unsigned int *year, unsigned int *month, unsigned int *day,
                                    unsigned int *hour, unsigned int *minute, unsigned int *second) {
    time_t t = time(NULL);
    struct tm tmv;
#if FLAME_WINDOWS
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    if (year) *year = (unsigned int)(tmv.tm_year + 1900);
    if (month) *month = (unsigned int)(tmv.tm_mon + 1);
    if (day) *day = (unsigned int)tmv.tm_mday;
    if (hour) *hour = (unsigned int)tmv.tm_hour;
    if (minute) *minute = (unsigned int)tmv.tm_min;
    if (second) *second = (unsigned int)tmv.tm_sec;
}

static int FLAME_SYSV api_file_read(const char *path, char *buf, unsigned int buf_size) {
    char full[8192];
    if (flame_join_path(path, full, sizeof full) != 0 || !buf || buf_size == 0) return -1;
    FILE *f = fopen(full, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, buf_size, f);
    fclose(f);
    return (int)n;
}

static int FLAME_SYSV api_file_write(const char *path, const char *buf, unsigned int len) {
    char full[8192];
    if (flame_join_path(path, full, sizeof full) != 0 || !buf) return -1;
    FILE *f = fopen(full, "wb");
    if (!f) return -1;
    size_t n = fwrite(buf, 1, len, f);
    fclose(f);
    return n == len ? 0 : -1;
}

static int FLAME_SYSV api_dir_list(const char *path, char *buf, unsigned int buf_size) {
    /* Empty path, "\" or "/" means the root, per fse.h. */
    char full[8192];
    if (!path || !path[0] || strcmp(path, "\\") == 0 || strcmp(path, "/") == 0) {
        if (strlen(g_root) + 1 > sizeof full) return -1;
        strcpy(full, g_root);
    } else if (flame_join_path(path, full, sizeof full) != 0) {
        return -1;
    }
    if (!buf || buf_size == 0) return -1;
    int count = 0;
    size_t used = 0;
    buf[0] = '\0';
#if FLAME_WINDOWS
    char pattern[8192];
    if (strlen(full) + 3 > sizeof pattern) return -1;
    snprintf(pattern, sizeof pattern, "%s\\*", full);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        size_t nl = strlen(fd.cFileName);
        size_t need = nl + ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0) + 1;
        if (used + need > buf_size) continue;
        memcpy(buf + used, fd.cFileName, nl);
        used += nl;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) buf[used++] = '/';
        buf[used++] = '\n';
        buf[used] = '\0';
        count++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(full);
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        size_t nl = strlen(e->d_name);
        struct stat st;
        char ep[8192];
        bool is_dir = false;
        if (strlen(full) + 1 + nl + 1 <= sizeof ep) {
            int w = snprintf(ep, sizeof ep, "%s/%s", full, e->d_name);
            if (w > 0 && (size_t)w < sizeof ep && stat(ep, &st) == 0 && S_ISDIR(st.st_mode)) is_dir = true;
        }
        size_t need = nl + (is_dir ? 1 : 0) + 1;
        if (used + need > buf_size) continue;
        memcpy(buf + used, e->d_name, nl);
        used += nl;
        if (is_dir) buf[used++] = '/';
        buf[used++] = '\n';
        buf[used] = '\0';
        count++;
    }
    closedir(d);
#endif
    return count;
}

static int FLAME_SYSV api_file_delete(const char *path) {
    char full[8192];
    if (flame_join_path(path, full, sizeof full) != 0) return -1;
    return remove(full) == 0 ? 0 : -1;
}

static int FLAME_SYSV api_file_rename(const char *old_path, const char *new_path) {
    char a[8192], b[8192];
    if (flame_join_path(old_path, a, sizeof a) != 0) return -1;
    if (flame_join_path(new_path, b, sizeof b) != 0) return -1;
    return rename(a, b) == 0 ? 0 : -1;
}

static int FLAME_SYSV api_file_mkdir(const char *path) {
    char full[8192];
    if (flame_join_path(path, full, sizeof full) != 0) return -1;
#if FLAME_WINDOWS
    return _mkdir(full) == 0 ? 0 : -1;
#else
    return mkdir(full, 0755) == 0 ? 0 : -1;
#endif
}

static int FLAME_SYSV api_file_exists(const char *path) {
    char full[8192];
    if (flame_join_path(path, full, sizeof full) != 0) return -1;
#if FLAME_WINDOWS
    struct _stat st;
    return _stat(full, &st) == 0 ? 1 : 0;
#else
    struct stat st;
    return stat(full, &st) == 0 ? 1 : 0;
#endif
}

static int FLAME_SYSV api_file_size(const char *path) {
    char full[8192];
    if (flame_join_path(path, full, sizeof full) != 0) return -1;
#if FLAME_WINDOWS
    struct _stat st;
    if (_stat(full, &st) != 0 || (st.st_mode & _S_IFREG) == 0) return -1;
    return (int)st.st_size;
#else
    struct stat st;
    if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    return (int)st.st_size;
#endif
}

/* ---- mapping the .fse at 0x300000 ---- */
/* The .fse format carries no .bss size: objcopy -O binary does
 * not emit NOBITS sections, so code_size stops where .bss
 * starts, and a .fse's globals live just past the mapped code.
 * FisixOS gets away with that because UEFI memory is flat and
 * unprotected — writes to .bss land in free RAM and work by
 * luck. A host OS pages memory, so unmapped .bss segfaults
 * (pathify/nano/reterm all crashed on their first global
 * write). Flame therefore maps 64 KiB of extra zeroed memory
 * after the code for .bss. Every shipped .fse needs under 9 KiB
 * of it (browsy 8,512 B is the biggest); 64 KiB leaves room.
 * A future .fse header revision could carry a real bss size
 * in a reserved field instead — see README.md. */
#define FLAME_BSS_SLACK (64 * 1024)

static void *flame_map(size_t size) {
#if FLAME_WINDOWS
    return VirtualAlloc((LPVOID)FLAME_FSE_LOAD_ADDRESS, size,
                        MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
    size_t pages = (size + 4095) & ~4095UL;
    void *p = mmap((void *)FLAME_FSE_LOAD_ADDRESS, pages,
                   PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}

static void flame_unmap(void *base, size_t size) {
#if FLAME_WINDOWS
    (void)size;
    VirtualFree(base, 0, MEM_RELEASE);
#else
    size_t pages = (size + 4095) & ~4095UL;
    munmap(base, pages);
#endif
}

static void flame_usage(const char *prog) {
    fprintf(stderr,
        "Flame %s — run a FisixOS .fse file natively on this computer.\n"
        "Usage: %s <file.fse> [--root DIR]\n"
        "  <file.fse>   the .fse to run (x86-64, FSE1 header, API v3)\n"
        "  --root DIR   sandbox root for the .fse's file calls (default: .)\n"
        "               absolute paths and \"..\" are rejected inside the sandbox.\n"
        "  --help       this message\n"
        "Keys go straight to the .fse (W/S/Q in CliPong, etc.).\n"
        "Ctrl-C exits. The .fse's exit code is Flame's exit code.\n",
        "1.0.0", prog);
}

int main(int argc, char **argv) {
    const char *fse_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            flame_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            if (strlen(argv[++i]) >= sizeof g_root) {
                fprintf(stderr, "flame: --root path too long\n");
                return 2;
            }
            strcpy(g_root, argv[i]);
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "flame: unknown option %s\n", argv[i]);
            flame_usage(argv[0]);
            return 2;
        } else if (!fse_path) {
            fse_path = argv[i];
        } else {
            fprintf(stderr, "flame: only one .fse file at a time\n");
            return 2;
        }
    }
    if (!fse_path) {
        flame_usage(argv[0]);
        return 2;
    }

#if FLAME_WINDOWS
    /* ANSI clear screen on Windows 10+: enable virtual terminal processing. */
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != INVALID_HANDLE_VALUE) {
        DWORD mode = 0;
        if (GetConsoleMode(hOut, &mode))
            SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
#else
    signal(SIGINT, flame_on_signal);
    signal(SIGTERM, flame_on_signal);
    signal(SIGSEGV, flame_on_signal);
#endif

    FILE *f = fopen(fse_path, "rb");
    if (!f) {
        fprintf(stderr, "flame: cannot open %s\n", fse_path);
        return 2;
    }
    fseek(f, 0, SEEK_END);
    long file_len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (file_len < (long)FLAME_FSE_HEADER_SIZE) {
        fprintf(stderr, "flame: %s is too small to be a .fse\n", fse_path);
        fclose(f);
        return 2;
    }
    unsigned char *file = malloc((size_t)file_len);
    if (!file || fread(file, 1, (size_t)file_len, f) != (size_t)file_len) {
        fprintf(stderr, "flame: cannot read %s\n", fse_path);
        fclose(f);
        return 2;
    }
    fclose(f);

    flame_header_t hdr;
    memcpy(&hdr, file, sizeof hdr);
    if (hdr.magic != FLAME_FSE_MAGIC) {
        fprintf(stderr, "flame: %s is not a .fse (bad magic %08x)\n", fse_path, hdr.magic);
        return 2;
    }
    if (hdr.version != FLAME_FSE_VERSION) {
        fprintf(stderr, "flame: %s has unsupported .fse version %u (want %u)\n",
                fse_path, hdr.version, FLAME_FSE_VERSION);
        return 2;
    }
    if (hdr.api_version > FLAME_FSE_API_VERSION) {
        fprintf(stderr, "flame: %s needs API v%u, Flame provides v%u\n",
                fse_path, hdr.api_version, FLAME_FSE_API_VERSION);
        return 2;
    }
    /* .fse header reserved[0] is the arch (boot/fse.h): 0 x86-64,
     * 1 AArch64, 2 RISC-V 64. This C Flame is x86-64 / System V
     * only — running another arch's machine code as x86-64 would
     * crash or, worse, do something unpredictable. Refuse it
     * and point at Flame-Go, which has a build per arch. */
    if (hdr.reserved[0] != 0) {
        const char *aname = hdr.reserved[0] == 1 ? "AArch64" :
                            hdr.reserved[0] == 2 ? "RISC-V 64" : "unknown";
        fprintf(stderr,
                "flame: %s is an %s .fse (arch %u), but this Flame "
                "build only runs x86-64 .fse files.\n"
                "Use Flame-Go (tools/flame-go) built for %s instead — "
                "it runs %s .fse natively, no Rosetta, no translation.\n",
                fse_path, aname, hdr.reserved[0], aname, aname);
        return 2;
    }
    if (hdr.code_size == 0 || hdr.code_size > FLAME_FSE_MAX_CODE_SIZE ||
        hdr.entry_offset < FLAME_FSE_HEADER_SIZE ||
        hdr.entry_offset >= FLAME_FSE_HEADER_SIZE + hdr.code_size ||
        (uint64_t)hdr.code_size + FLAME_FSE_HEADER_SIZE > (uint64_t)file_len) {
        fprintf(stderr, "flame: %s has a bad header (entry_offset=%u code_size=%u)\n",
                fse_path, hdr.entry_offset, hdr.code_size);
        return 2;
    }

    void *base = flame_map(hdr.code_size + FLAME_BSS_SLACK);
    if (!base) {
        fprintf(stderr, "flame: cannot map code at 0x300000 — is another .fse already running?\n");
        return 2;
    }
    memcpy(base, file + FLAME_FSE_HEADER_SIZE, hdr.code_size);
    /* The slack after the code is already zeroed (fresh anonymous
     * mapping / committed VirtualAlloc), which is exactly what
     * .bss needs. */
    free(file);

    flame_api_t api = {
        api_print, api_print_u64, api_newline, api_read_key,
        api_file_read, api_file_write, api_dir_list, api_file_delete,
        api_file_rename, api_file_mkdir, api_file_exists, api_file_size,
        api_get_time, api_clear_screen, api_sleep_ms, api_poll_key,
    };

#if !FLAME_WINDOWS
    flame_make_raw();
#endif
    flame_entry_t entry = (flame_entry_t)((unsigned char *)base + (hdr.entry_offset - FLAME_FSE_HEADER_SIZE));
    int rc = entry(&api);
#if !FLAME_WINDOWS
    flame_restore_terminal();
#endif
    flame_unmap(base, hdr.code_size + FLAME_BSS_SLACK);
    return rc;
}
