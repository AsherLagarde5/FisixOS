/* fisix_libc.c - minimal freestanding libc for the FisixOS kernel.
 *
 * See fisix_libc.h for the contract. Everything here is a plain
 * byte loop on purpose: no word-at-a-time tricks, no SIMD, and
 * no calls to other libc functions, so these work before any
 * other subsystem is up and never allocate.
 *
 * NOTE on compiler pattern-matching: GCC can recognise a
 * copy/set loop and rewrite it as a call to memcpy/memset.
 * That is fine for the fisix_* functions (they are not the
 * standard names, so no self-call is possible). The plain
 * memcpy/memset/memmove/strlen/memcmp/strchr the kernel links
 * against are defined in kernel/drivers/deb.c, NOT here, so
 * this file never redefines them; see fisix_libc.h.
 */
#include "fisix_libc.h"

/* ---------- memory ---------- */

void *fisix_memset(void *dst, int v, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    size_t i;
    if (!dst) return dst; /* NULL-tolerant, like fisix_strcpy */
    for (i = 0; i < n; i++) d[i] = (uint8_t)v;
    return dst;
}

void *fisix_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    if (!dst || !src) return dst;
    for (i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *fisix_memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    if (!dst || !src || d == s || n == 0) return dst;
    if (d < s) {
        for (i = 0; i < n; i++) d[i] = s[i];
    } else {
        /* Copy backwards so an overlapping source is not
         * clobbered before it is read. */
        i = n;
        while (i-- > 0) d[i] = s[i];
    }
    return dst;
}

int fisix_memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    size_t i;
    /* NULL sorts before any real buffer instead of faulting. */
    if (a == b || n == 0) return 0;
    if (!a) return -1;
    if (!b) return 1;
    for (i = 0; i < n; i++) {
        if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    }
    return 0;
}

void *fisix_memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t i;
    if (!s) return NULL;
    for (i = 0; i < n; i++) {
        if (p[i] == (uint8_t)c) return (void *)(p + i);
    }
    return NULL;
}

/* ---------- strings ---------- */

size_t fisix_strlen(const char *s)
{
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

size_t fisix_strnlen(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s && s[n]) n++;
    return n;
}

char *fisix_strcpy(char *dst, const char *src)
{
    size_t i = 0;
    /* NULL-tolerant like fisix_strlen above: a NULL dst has
     * nowhere to write, and a NULL src copies as "" so dst
     * still ends up a valid empty string instead of faulting. */
    if (!dst) return dst;
    if (!src) { dst[0] = 0; return dst; }
    while (src[i]) { dst[i] = src[i]; i++; }
    dst[i] = 0;
    return dst;
}

char *fisix_strncpy(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    /* Standard strncpy: copy up to n bytes, NUL-pad the rest
     * when src is shorter; NOT NUL-terminated when src is
     * longer than n. Prefer fisix_strlcpy for bounded copies
     * into a buffer that must stay a valid string. */
    if (!dst) return dst;
    if (!src) src = ""; /* NULL src NUL-pads like "" */
    while (i < n && src[i]) { dst[i] = src[i]; i++; }
    while (i < n) { dst[i] = 0; i++; }
    return dst;
}

int fisix_strcmp(const char *a, const char *b)
{
    size_t i = 0;
    /* NULL compares as "" (fisix_strlen(NULL) == 0), so a
     * missing string sorts before any non-empty one instead
     * of faulting on the first byte. */
    if (!a) a = "";
    if (!b) b = "";
    while (a[i] && a[i] == b[i]) i++;
    return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
}

int fisix_strncmp(const char *a, const char *b, size_t n)
{
    size_t i = 0;
    if (!a) a = ""; /* NULL compares as "", like fisix_strcmp */
    if (!b) b = "";
    if (n == 0) return 0;
    while (i < n - 1 && a[i] && a[i] == b[i]) i++;
    return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
}

char *fisix_strcat(char *dst, const char *src)
{
    size_t i, j = 0;
    /* NULL-tolerant like fisix_strcpy: a NULL dst has nowhere
     * to append, and a NULL src appends nothing (dst is left
     * untouched) instead of faulting on src[0]. Without this,
     * fisix_strlen(NULL) == 0 made a NULL dst write dst[0]. */
    if (!dst || !src) return dst;
    i = fisix_strlen(dst);
    while (src[j]) { dst[i++] = src[j++]; }
    dst[i] = 0;
    return dst;
}

char *fisix_strncat(char *dst, const char *src, size_t n)
{
    size_t i, j = 0;
    if (!dst || !src) return dst; /* see fisix_strcat */
    i = fisix_strlen(dst);
    while (j < n && src[j]) { dst[i++] = src[j++]; }
    dst[i] = 0;
    return dst;
}

char *fisix_strchr(const char *s, int c)
{
    /* The standard converts c to char first, so a c that
     * wraps to 0 (e.g. 256) searches for the terminating
     * NUL, not for a byte that can never appear. */
    char want = (char)c;
    while (s && *s) {
        if (*s == want) return (char *)s;
        s++;
    }
    /* strchr finds the terminating NUL when c == 0. */
    if (want == 0 && s) return (char *)s;
    return NULL;
}

char *fisix_strrchr(const char *s, int c)
{
    const char *last = NULL;
    char want = (char)c; /* converted first, see fisix_strchr */
    if (!s) return NULL;
    while (*s) {
        if (*s == want) last = s;
        s++;
    }
    if (want == 0) return (char *)s;
    return (char *)last;
}

char *fisix_strstr(const char *hay, const char *needle)
{
    size_t i, j;
    if (!hay || !needle) return NULL;
    if (!*needle) return (char *)hay;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j] && hay[i + j] == needle[j]; j++)
            ;
        if (!needle[j]) return (char *)(hay + i);
    }
    return NULL;
}

size_t fisix_strlcpy(char *dst, const char *src, size_t cap)
{
    size_t i = 0;
    /* NULL-tolerant like fisix_strcpy: a NULL src copies as ""
     * (fisix_strlen(NULL) == 0 but src[i] would fault), and a
     * NULL dst just reports the source length, same as cap 0. */
    if (!src) src = "";
    if (!dst || cap == 0) return fisix_strlen(src);
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
    return fisix_strlen(src);
}

size_t fisix_strlcat(char *dst, const char *src, size_t cap)
{
    size_t dlen;
    /* See fisix_strlcpy: NULL src appends nothing, and a NULL
     * dst reports the source length instead of writing to it. */
    if (!src) src = "";
    if (!dst) return fisix_strlen(src);
    dlen = fisix_strnlen(dst, cap);
    size_t slen = fisix_strlen(src);
    size_t i = 0;
    if (dlen == cap) return cap + slen; /* no room, dst unusable */
    while (src[i] && dlen + i + 1 < cap) {
        dst[dlen + i] = src[i];
        i++;
    }
    dst[dlen + i] = 0;
    return dlen + slen;
}

/* ---------- numbers ---------- */

static int fisix_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' ||
           c == '\f' || c == '\r';
}

static int fisix_digit_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

unsigned long fisix_strtoul(const char *s, char **end, int base)
{
    const char *p = s;
    unsigned long v = 0;
    int overflow = 0, neg = 0, any = 0;
    if (!s) {
        if (end) *end = (char *)s;
        return 0;
    }
    while (fisix_is_space(*p)) p++;
    if (*p == '+' || *p == '-') { neg = (*p == '-'); p++; }
    /* The value is unsigned, so a leading '-' wraps (negated
     * below), as the standard requires for strtoul. */
    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X') &&
            fisix_digit_val(p[2]) >= 0 && fisix_digit_val(p[2]) < 16) {
            base = 16;
            p += 2;
        } else if (p[0] == '0') {
            base = 8;
            any = 1; /* the leading 0 is itself a digit */
            p++;
        } else {
            base = 10;
        }
    } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') &&
               fisix_digit_val(p[2]) >= 0 && fisix_digit_val(p[2]) < 16) {
        p += 2;
    }
    if (base < 2 || base > 36) {
        if (end) *end = (char *)s;
        return 0;
    }
    while (*p) {
        int d = fisix_digit_val(*p);
        if (d < 0 || d >= base) break;
        if (v > ((unsigned long)-1 - (unsigned long)d) /
                    (unsigned long)base)
            overflow = 1; /* next step would wrap */
        v = v * (unsigned long)base + (unsigned long)d;
        any = 1;
        p++;
    }
    /* No digits converted: end points at the original string,
     * not past any leading spaces/sign, as strtoul requires. */
    if (end) *end = (char *)(any ? p : s);
    if (!any) return 0;
    if (overflow) return (unsigned long)-1;
    return neg ? (unsigned long)(0UL - v) : v;
}

long fisix_strtol(const char *s, char **end, int base)
{
    const char *p = s;
    int neg = 0;
    unsigned long v;
    char *tmp_end = NULL;
    if (!s) {
        if (end) *end = (char *)s;
        return 0;
    }
    while (fisix_is_space(*p)) p++;
    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }
    v = fisix_strtoul(p, &tmp_end, base);
    /* No conversion (or invalid base): end is the original
     * string, not past the spaces/sign stripped above. */
    if (end) *end = (tmp_end == p) ? (char *)s : tmp_end;
    if (v > (unsigned long)0x7fffffffffffffffUL) {
        /* Overflow: clamp. The standard would set errno; the
         * kernel has no errno, so the clamp is the signal. */
        return neg ? (long)0x8000000000000000UL : (long)0x7fffffffffffffffUL;
    }
    return neg ? -(long)v : (long)v;
}

int fisix_atoi(const char *s)
{
    return (int)fisix_strtol(s, NULL, 10);
}
