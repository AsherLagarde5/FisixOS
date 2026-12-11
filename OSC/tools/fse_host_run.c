/* fse_host_run.c — run a .fse on the host, with a stub API table.
 *
 * This is how Rust (and C) .fse files get actually executed and
 * verified without booting FisixOS: the flat binary is mapped at
 * its link address 0x300000, a host API table (print -> stdout,
 * poll_key -> a scripted key, sleep_ms -> usleep, etc.) is passed
 * in, and fse_main is called like the loader would call it.
 *
 * Usage: gcc -O1 -o /tmp/fse_host_run tools/fse_host_run.c
 *        /tmp/fse_host_run <file.fse> [max_polls_before_q]
 * Exit code is fse_main's return value. poll_key returns -1
 * until max_polls, then 'q' (so a real-time game like CliPong
 * draws a few frames and quits instead of looping forever).
 * read_key returns 'q' immediately.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>

static int g_polls = 0;
static int g_max_polls = 20;

static void h_print(const unsigned char *s) { fputs((const char *)s, stdout); fflush(stdout); }
static void h_print_u64(uint64_t v) { printf("%llu", (unsigned long long)v); fflush(stdout); }
static void h_newline(void) { putchar('\n'); fflush(stdout); }
static int32_t h_read_key(void) { return 'q'; }
static int32_t h_file_read(const unsigned char *p, unsigned char *b, uint32_t n) { (void)p; (void)b; (void)n; return -1; }
static int32_t h_file_write(const unsigned char *p, const unsigned char *b, uint32_t n) { (void)p; (void)b; (void)n; return -1; }
static int32_t h_dir_list(const unsigned char *p, unsigned char *b, uint32_t n) { (void)p; (void)b; (void)n; return -1; }
static int32_t h_file_delete(const unsigned char *p) { (void)p; return -1; }
static int32_t h_file_rename(const unsigned char *a, const unsigned char *b) { (void)a; (void)b; return -1; }
static int32_t h_file_mkdir(const unsigned char *p) { (void)p; return -1; }
static int32_t h_file_exists(const unsigned char *p) { (void)p; return 0; }
static int32_t h_file_size(const unsigned char *p) { (void)p; return -1; }
static void h_get_time(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t *e, uint32_t *f) { if (a) *a=2026; if (b) *b=12; if (c) *c=7; if (d) *d=0; if (e) *e=0; if (f) *f=0; }
static void h_clear(void) { puts("[clear]"); fflush(stdout); }
static void h_sleep(uint32_t ms) { usleep(ms * 1000); }
static int32_t h_poll_key(void) {
    if (++g_polls >= g_max_polls) return 'q';
    return -1;
}

typedef struct {
    void (*print)(const unsigned char *);
    void (*print_u64)(uint64_t);
    void (*print_newline)(void);
    int32_t (*read_key)(void);
    int32_t (*file_read)(const unsigned char *, unsigned char *, uint32_t);
    int32_t (*file_write)(const unsigned char *, const unsigned char *, uint32_t);
    int32_t (*dir_list)(const unsigned char *, unsigned char *, uint32_t);
    int32_t (*file_delete)(const unsigned char *);
    int32_t (*file_rename)(const unsigned char *, const unsigned char *);
    int32_t (*file_mkdir)(const unsigned char *);
    int32_t (*file_exists)(const unsigned char *);
    int32_t (*file_size)(const unsigned char *);
    void (*get_time)(uint32_t *, uint32_t *, uint32_t *, uint32_t *, uint32_t *, uint32_t *);
    void (*clear_screen)(void);
    void (*sleep_ms)(uint32_t);
    int32_t (*poll_key)(void);
} api_t;

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s file.fse [max_polls]\n", argv[0]); return 2; }
    if (argc >= 3) g_max_polls = atoi(argv[2]);
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("fopen"); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc(n);
    if (fread(buf, 1, n, f) != (size_t)n) return 2;
    fclose(f);
    uint32_t magic, ver, entry_off, code_size, api_ver;
    memcpy(&magic, buf, 4); memcpy(&ver, buf + 4, 4);
    memcpy(&entry_off, buf + 8, 4); memcpy(&code_size, buf + 12, 4);
    memcpy(&api_ver, buf + 16, 4);
    if (magic != 0x31455346) { fprintf(stderr, "bad magic %08x\n", magic); return 2; }
    printf("fse: version=%u entry_offset=%u code_size=%u api_version=%u\n",
           ver, entry_off, code_size, api_ver);
    size_t map_size = (code_size + 0xfff) & ~0xfffUL;
    void *base = mmap((void *)0x300000, map_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (base == MAP_FAILED) {
        base = mmap((void *)0x300000, map_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    }
    if (base == MAP_FAILED) { perror("mmap 0x300000"); return 2; }
    memcpy(base, buf + 64, code_size);
    api_t api = { h_print, h_print_u64, h_newline, h_read_key, h_file_read,
                  h_file_write, h_dir_list, h_file_delete, h_file_rename,
                  h_file_mkdir, h_file_exists, h_file_size, h_get_time,
                  h_clear, h_sleep, h_poll_key };
    typedef int32_t (*fse_main_t)(api_t *);
    fse_main_t entry = (fse_main_t)((unsigned char *)base + (entry_off - 64));
    int rc = entry(&api);
    printf("\nfse_main returned %d (polls=%d)\n", rc, g_polls);
    return rc;
}
