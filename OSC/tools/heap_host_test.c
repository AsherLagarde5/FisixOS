/* heap_host_test.c - host test for the FisixOS kernel libc + heap.
 *
 * Links the REAL kernel/lib/fisix_libc.c + kernel/lib/fisix_heap.c
 * on the host, against a page provider of plain malloc'ed 4 KiB
 * pages (the kernel uses the ring-3 frame allocator instead; see
 * fisix_heap_init_kernel()). What it proves, without QEMU:
 *   1. the libc string/memory helpers behave like the C
 *      standard ones, including the overlap cases of memmove,
 *      the NUL rules of strncpy/strlcpy/strlcat, and the base
 *      and overflow rules of strtol/strtoul;
 *   2. the heap allocates, frees, coalesces and grows by
 *      pages; calloc zeroes; realloc keeps data across grow /
 *      shrink / NULL / 0; strdup copies;
 *   3. the heap fails cleanly: oversize requests and out of
 *      pages return NULL, a wild free does not corrupt the
 *      list, and fisix_heap_check() reports an intact heap.
 * What it does NOT prove (QEMU does): the kernel backend
 * (ring3_alloc_frame as the page provider), the boot
 * self-check in kernel_startup, and anything that needs real
 * hardware. Those run under QEMU; see docs/LIBC_HEAP.md.
 *
 * Build from OSC/:
 *   gcc -O1 -g -Wall -Wextra -DFISIX_HOST_TEST -Ikernel -Ikernel/drivers \
 *       -Iboot tools/heap_host_test.c kernel/lib/fisix_libc.c \
 *       kernel/lib/fisix_heap.c -o /tmp/heap_host_test
 * Run:
 *   /tmp/heap_host_test
 * Exit code is 0 when every check passes, 1 otherwise.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "lib/fisix_libc.h"
#include "lib/fisix_heap.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS: "); printf(__VA_ARGS__); printf("\n"); } \
    else { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* ---- page provider: host malloc'ed 4 KiB pages ---- */
static int g_pages_out = 0;

static void *test_alloc_page(void)
{
    void *p = malloc(FISIX_HEAP_PAGE_SIZE);
    if (p) {
        memset(p, 0, FISIX_HEAP_PAGE_SIZE);
        g_pages_out++;
    }
    return p;
}

static void test_free_page(void *page)
{
    if (!page) return;
    g_pages_out--;
    free(page);
}

/* Write a pattern, then verify it. */
static void fill_pat(uint8_t *p, size_t n, uint8_t seed)
{
    size_t i;
    for (i = 0; i < n; i++) p[i] = (uint8_t)(seed + i * 7);
}

static int check_pat(const uint8_t *p, size_t n, uint8_t seed)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (p[i] != (uint8_t)(seed + i * 7)) return 0;
    }
    return 1;
}

static void test_libc(void)
{
    char buf[64];
    char tmp[32];
    uint8_t m[32];
    char *e = NULL;
    size_t i;

    /* memset / memcpy / memcmp / memchr */
    fisix_memset(m, 0xAB, sizeof(m));
    CHECK(m[0] == 0xAB && m[31] == 0xAB, "memset fills");
    fisix_memset(m, 0, 0);
    CHECK(m[0] == 0xAB, "memset n=0 leaves bytes alone");
    fisix_memset(tmp, 0, sizeof(tmp));
    fisix_memcpy(tmp, "hello", 6);
    CHECK(fisix_memcmp(tmp, "hello", 6) == 0, "memcpy + memcmp equal");
    CHECK(fisix_memcmp("abc", "abd", 3) < 0, "memcmp orders a<b");
    CHECK(fisix_memcmp("abd", "abc", 3) > 0, "memcmp orders a>b");
    CHECK(fisix_memcmp("abc", "abc", 0) == 0, "memcmp n=0 is equal");
    {
        /* Bind the literals to variables: comparing pointers
         * from two separate occurrences of one literal would
         * rely on the compiler merging them. */
        const char *abcabc = "abcabc";
        const char *hello = "hello";
        const char *hello_world = "hello world";
        CHECK(fisix_memchr(abcabc, 'b', 6) == (void *)(abcabc + 1),
              "memchr finds first");
        CHECK(fisix_memchr("abc", 'z', 3) == NULL, "memchr missing is NULL");
        CHECK(fisix_memchr("abc", 'c', 2) == NULL, "memchr honours n");
        CHECK(fisix_strchr(hello, 'l') == hello + 2, "strchr first");
        CHECK(fisix_strrchr(hello, 'l') == hello + 3, "strrchr last");
        CHECK(fisix_strchr(hello, 'z') == NULL, "strchr missing");
        CHECK(fisix_strchr(hello, 0) == hello + 5, "strchr finds NUL");
        CHECK(fisix_strstr(hello_world, "world") == hello_world + 6,
              "strstr finds");
        CHECK(fisix_strstr(hello, "z") == NULL, "strstr missing");
        CHECK(fisix_strstr(hello, "") == hello, "strstr empty needle");
    }

    /* memmove, overlapping both ways */
    fisix_memcpy(m, "0123456789", 11);
    fisix_memmove(m + 2, m, 5);
    CHECK(fisix_memcmp(m, "0101234789", 10) == 0,
          "memmove forward overlap");
    fisix_memcpy(m, "0123456789", 11);
    fisix_memmove(m, m + 2, 5);
    CHECK(fisix_memcmp(m, "2345656789", 10) == 0,
          "memmove backward overlap");
    CHECK(fisix_memmove(m, m, 4) == (void *)m, "memmove same address");

    /* strlen / strnlen */
    CHECK(fisix_strlen("") == 0, "strlen empty");
    CHECK(fisix_strlen("fisix") == 5, "strlen");
    CHECK(fisix_strlen(NULL) == 0, "strlen NULL is 0 (fisix extension)");
    CHECK(fisix_strnlen("abcdef", 3) == 3, "strnlen caps");
    CHECK(fisix_strnlen("ab", 10) == 2, "strnlen short string");

    /* strcpy / strncpy */
    fisix_strcpy(buf, "hello");
    CHECK(fisix_strcmp(buf, "hello") == 0, "strcpy");
    fisix_memset(buf, 'X', sizeof(buf));
    fisix_strncpy(buf, "hi", 6);
    CHECK(buf[0] == 'h' && buf[1] == 'i' && buf[2] == 0 &&
          buf[3] == 0 && buf[5] == 0, "strncpy NUL-pads");
    fisix_strncpy(buf, "toolongstring", 4);
    CHECK(fisix_memcmp(buf, "tool", 4) == 0,
          "strncpy truncates without NUL");

    /* strcmp / strncmp */
    CHECK(fisix_strcmp("a", "a") == 0, "strcmp equal");
    CHECK(fisix_strcmp("a", "b") < 0, "strcmp less");
    CHECK(fisix_strcmp("b", "a") > 0, "strcmp greater");
    CHECK(fisix_strcmp("ab", "a") > 0, "strcmp prefix is greater");
    CHECK(fisix_strncmp("abc", "abd", 2) == 0, "strncmp limited");
    CHECK(fisix_strncmp("abc", "abd", 3) < 0, "strncmp full");
    CHECK(fisix_strncmp("abc", "abd", 0) == 0, "strncmp n=0");

    /* strcat / strncat */
    fisix_strcpy(buf, "foo");
    fisix_strcat(buf, "bar");
    CHECK(fisix_strcmp(buf, "foobar") == 0, "strcat");
    fisix_strcpy(buf, "foo");
    fisix_strncat(buf, "barbaz", 3);
    CHECK(fisix_strcmp(buf, "foobar") == 0, "strncat limited");

    /* strchr / strrchr / strstr: covered above, with the
     * literals bound to variables. */

    /* strlcpy / strlcat (the old r3_strcpy/r3_strcat semantics) */
    CHECK(fisix_strlcpy(buf, "hello", sizeof(buf)) == 5 &&
          fisix_strcmp(buf, "hello") == 0, "strlcpy fits");
    CHECK(fisix_strlcpy(buf, "hello world", 6) == 11 &&
          fisix_strcmp(buf, "hello") == 0, "strlcpy truncates + NULs");
    CHECK(fisix_strlcpy(buf, "hello", 0) == 5, "strlcpy cap 0");
    fisix_strcpy(buf, "foo");
    CHECK(fisix_strlcat(buf, "bar", sizeof(buf)) == 6 &&
          fisix_strcmp(buf, "foobar") == 0, "strlcat fits");
    fisix_strcpy(buf, "foo");
    CHECK(fisix_strlcat(buf, "barbaz", 6) == 9 &&
          fisix_strcmp(buf, "fooba") == 0, "strlcat truncates + NULs");

    /* strtol / strtoul / atoi */
    CHECK(fisix_strtol("123", NULL, 10) == 123, "strtol decimal");
    CHECK(fisix_strtol("-42", NULL, 10) == -42, "strtol negative");
    CHECK(fisix_strtol("  +77xyz", &e, 10) == 77 && e &&
          fisix_strcmp(e, "xyz") == 0, "strtol endptr");
    CHECK(fisix_strtol("0x1F", NULL, 0) == 31, "strtol base 0 hex");
    CHECK(fisix_strtol("010", NULL, 0) == 8, "strtol base 0 octal");
    CHECK(fisix_strtol("ff", NULL, 16) == 255, "strtol hex");
    CHECK(fisix_strtol("0x", &e, 0) == 0 && e && e[0] == 'x',
          "strtol bare 0x stops at x");
    CHECK(fisix_strtol("9999999999999999999999", NULL, 10) ==
          (long)0x7fffffffffffffffL, "strtol clamps on overflow");
    CHECK(fisix_strtoul("18446744073709551616", NULL, 10) ==
          (unsigned long)-1, "strtoul clamps on overflow");
    CHECK(fisix_atoi(" -12") == -12, "atoi");
    for (i = 0; i < sizeof(buf); i++) (void)buf[i];
}

static void test_heap(void)
{
    void *p1, *p2, *p3, *big;
    char *s;
    int *arr;
    void *blocks[40];
    size_t used_before;
    int i, nblocks = 0;

    /* init: fresh heap, one page grabbed, second init refused */
    CHECK(fisix_heap_ready() == 0, "heap not ready before init");
    CHECK(fisix_malloc(16) == NULL, "malloc before init is NULL");
    CHECK(fisix_heap_init(test_alloc_page, test_free_page, 4) == 0,
          "heap init (4 page cap)");
    CHECK(fisix_heap_ready() == 1, "heap ready after init");
    CHECK(fisix_heap_init(test_alloc_page, test_free_page, 4) != 0,
          "second init refused");
    CHECK(fisix_heap_pages_grabbed() == 1, "init grabs one page");
    CHECK(fisix_heap_bytes_total() == 4096, "total is one page");
    CHECK(fisix_heap_check() == 0, "heap check after init");

    /* basic malloc/free + pattern */
    p1 = fisix_malloc(64);
    CHECK(p1 != NULL, "malloc 64");
    CHECK(((uintptr_t)p1 % 16) == 0, "malloc is 16-byte aligned");
    fill_pat((uint8_t *)p1, 64, 0x11);
    CHECK(check_pat((const uint8_t *)p1, 64, 0x11), "pattern survives");
    used_before = fisix_heap_bytes_used();
    CHECK(used_before > 0, "used bytes tracked");
    CHECK(fisix_heap_bytes_used() + fisix_heap_bytes_free() ==
          fisix_heap_bytes_total(), "used + free == total");
    CHECK(fisix_heap_check() == 0, "heap check after malloc");
    fisix_free(p1);
    CHECK(fisix_heap_bytes_used() == 0, "used back to 0 after free");
    CHECK(fisix_heap_check() == 0, "heap check after free");

    /* malloc(0) returns a block, free(NULL) is a no-op */
    p1 = fisix_malloc(0);
    CHECK(p1 != NULL, "malloc(0) returns a block");
    fisix_free(p1);
    fisix_free(NULL);
    CHECK(fisix_heap_check() == 0, "heap check after free(NULL)");

    /* oversize: over one page must fail cleanly */
    CHECK(fisix_malloc(FISIX_HEAP_MAX_ALLOC + 1) == NULL,
          "malloc over one page is NULL");
    /* huge sizes near SIZE_MAX must not wrap the unit math
     * into a tiny block (calloc(1, SIZE_MAX) used to memset
     * SIZE_MAX bytes into one) */
    CHECK(fisix_malloc((size_t)-1) == NULL,
          "malloc(SIZE_MAX) is NULL, no wrap");
    CHECK(fisix_malloc((size_t)-16) == NULL,
          "malloc(SIZE_MAX-15) is NULL, no wrap");
    CHECK(fisix_calloc(1, (size_t)-1) == NULL,
          "calloc(1, SIZE_MAX) is NULL, no wrap");
    CHECK(fisix_heap_check() == 0, "heap check after huge-size refusals");
    big = fisix_malloc(FISIX_HEAP_MAX_ALLOC);
    CHECK(big != NULL, "malloc of exactly one page minus header");
    fill_pat((uint8_t *)big, FISIX_HEAP_MAX_ALLOC, 0x22);
    CHECK(check_pat((const uint8_t *)big, FISIX_HEAP_MAX_ALLOC, 0x22),
          "max-size pattern survives");
    fisix_free(big);
    CHECK(fisix_heap_check() == 0, "heap check after max alloc/free");

    /* calloc: zeroes, and overflow is refused */
    arr = (int *)fisix_calloc(16, sizeof(int));
    CHECK(arr != NULL, "calloc 16 ints");
    {
        int allzero = 1;
        for (i = 0; i < 16; i++) {
            if (arr[i] != 0) allzero = 0;
        }
        CHECK(allzero, "calloc zeroes");
    }
    fisix_free(arr);
    CHECK(fisix_calloc((size_t)-1, 2) == NULL, "calloc overflow is NULL");
    {
        void *c0 = fisix_calloc(0, 16);
        CHECK(c0 != NULL, "calloc(0, n) returns a block");
        fisix_free(c0);
    }

    /* strdup */
    s = fisix_strdup("fisixos");
    CHECK(s != NULL && fisix_strcmp(s, "fisixos") == 0, "strdup copies");
    CHECK(fisix_strdup(NULL) == NULL, "strdup(NULL) is NULL");
    fisix_free(s);

    /* realloc: grow keeps data, shrink keeps data, NULL/0 rules */
    p1 = fisix_malloc(32);
    fill_pat((uint8_t *)p1, 32, 0x33);
    p2 = fisix_realloc(p1, 200);
    CHECK(p2 != NULL && check_pat((const uint8_t *)p2, 32, 0x33),
          "realloc grow keeps data");
    p3 = fisix_realloc(p2, 16);
    CHECK(p3 != NULL && check_pat((const uint8_t *)p3, 16, 0x33),
          "realloc shrink keeps data");
    p2 = fisix_realloc(NULL, 48);
    CHECK(p2 != NULL, "realloc(NULL) is malloc");
    fisix_free(p2);
    fisix_free(p3);
    p1 = fisix_malloc(48);
    CHECK(fisix_realloc(p1, 0) == NULL, "realloc(p, 0) frees + NULL");
    CHECK(fisix_heap_check() == 0, "heap check after realloc cases");
    /* realloc to a huge size fails and leaves the block alone;
     * realloc of a wild pointer is refused, not trusted */
    p1 = fisix_malloc(64);
    fill_pat((uint8_t *)p1, 64, 0x44);
    CHECK(fisix_realloc(p1, (size_t)-1) == NULL,
          "realloc to SIZE_MAX is NULL");
    CHECK(check_pat((const uint8_t *)p1, 64, 0x44),
          "block intact after refused realloc");
    {
        static _Alignas(16) char fake[64];
        memset(fake, 0x41, sizeof fake);
        CHECK(fisix_realloc(fake + 16, 32) == NULL,
              "realloc of wild pointer is NULL");
    }
    fisix_free(p1);
    CHECK(fisix_heap_check() == 0, "heap check after realloc refusals");

    /* fragmentation: many blocks, free every other one, then a
     * big block must still fit (coalescing + page growth). */
    for (i = 0; i < 40; i++) {
        blocks[i] = fisix_malloc(100);
        if (!blocks[i]) break;
        nblocks++;
        fill_pat((uint8_t *)blocks[i], 100, (uint8_t)i);
    }
    CHECK(nblocks == 40, "40 x 100-byte blocks allocated");
    CHECK(fisix_heap_pages_grabbed() > 1, "heap grew past one page");
    for (i = 0; i < nblocks; i += 2) fisix_free(blocks[i]);
    CHECK(fisix_heap_check() == 0, "heap check after half-free");
    big = fisix_malloc(2000);
    CHECK(big != NULL, "2 KiB block fits in fragmented heap");
    if (big) fisix_free(big);
    for (i = 1; i < nblocks; i += 2) {
        CHECK(check_pat((const uint8_t *)blocks[i], 100, (uint8_t)i),
              "surviving block intact");
        fisix_free(blocks[i]);
    }
    CHECK(fisix_heap_bytes_used() == 0, "used back to 0 after cleanup");
    CHECK(fisix_heap_check() == 0, "heap check after cleanup");

    /* out of pages: with a 4-page cap, keep allocating 1 KiB
     * blocks until NULL, then free everything and the heap
     * must work again. */
    nblocks = 0;
    for (i = 0; i < 40; i++) {
        blocks[i] = fisix_malloc(1024);
        if (!blocks[i]) break;
        nblocks++;
    }
    CHECK(nblocks > 0 && nblocks < 40 && blocks[nblocks] == NULL,
          "OOM: malloc returns NULL at the page cap");
    CHECK(fisix_heap_pages_grabbed() == 4, "OOM: cap of 4 pages hit");
    CHECK(fisix_heap_check() == 0, "heap check at OOM");
    for (i = 0; i < nblocks; i++) fisix_free(blocks[i]);
    CHECK(fisix_heap_check() == 0, "heap check after OOM cleanup");
    p1 = fisix_malloc(64);
    CHECK(p1 != NULL, "malloc works again after OOM cleanup");
    fisix_free(p1);

    /* wild free: must not corrupt the list */
    fisix_free((void *)0x1234);
    fisix_free((void *)((uintptr_t)blocks[0] + 1)); /* misaligned */
    CHECK(fisix_heap_check() == 0, "heap check after wild frees");
    p1 = fisix_malloc(64);
    CHECK(p1 != NULL, "malloc works after wild frees");
    fisix_free(p1);

    /* kernel backend is unavailable on the host */
    CHECK(fisix_heap_init_kernel() != 0,
          "heap_init_kernel fails on host (no frames)");
}

int main(void)
{
    test_libc();
    test_heap();
    printf("\nheap_host_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
