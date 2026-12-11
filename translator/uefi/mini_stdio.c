/* Minimal stdio for the freestanding UEFI app: memset/memcpy/memmove,
 * a bump malloc, and a small vsnprintf/snprintf (same subset as the
 * bare-metal harness: %s %c %d %u %x %llx %llu %%). */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include "mini_stdio.h"

void *memset(void *d, int c, size_t n) {
    uint8_t *p = (uint8_t *)d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}
void *memcpy(void *d, const void *s, size_t n) {
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    if (dp <= sp) { while (n--) *dp++ = *sp++; }
    else { dp += n; sp += n; while (n--) *--dp = *--sp; }
    return d;
}

static uint8_t heap_pool[256 * 1024];
static size_t heap_off;
void *malloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (heap_off + n > sizeof(heap_pool)) return 0;
    void *p = heap_pool + heap_off;
    heap_off += n;
    return p;
}
void free(void *p) { (void)p; }

void (*mini_puts_hook)(const char *s);

static void out_num(char *out, size_t *pos, size_t max, uint64_t v, int base,
                    int neg) {
    char tmp[32];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v) {
        int d = (int)(v % (uint64_t)base);
        tmp[i++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v /= (uint64_t)base;
    }
    if (neg && *pos < max) out[(*pos)++] = '-';
    while (i > 0 && *pos < max) out[(*pos)++] = tmp[--i];
}
int vsnprintf(char *out, size_t max, const char *fmt, va_list ap) {
    size_t pos = 0;
    if (max == 0) return 0;
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            if (pos < max - 1) out[pos++] = *p;
            continue;
        }
        p++;
        int ll = 0;
        while (*p == 'l') { ll++; p++; }
        switch (*p) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s && pos < max - 1) out[pos++] = *s++;
            break; }
        case 'c': {
            int c = va_arg(ap, int);
            if (pos < max - 1) out[pos++] = (char)c;
            break; }
        case 'd': case 'i': {
            int64_t v = ll ? va_arg(ap, int64_t) : va_arg(ap, int);
            if (v < 0) out_num(out, &pos, max - 1, (uint64_t)(-v), 10, 1);
            else out_num(out, &pos, max - 1, (uint64_t)v, 10, 0);
            break; }
        case 'u': {
            uint64_t v = ll ? va_arg(ap, uint64_t) : va_arg(ap, unsigned);
            out_num(out, &pos, max - 1, v, 10, 0);
            break; }
        case 'x': {
            uint64_t v = ll ? va_arg(ap, uint64_t) : va_arg(ap, unsigned);
            out_num(out, &pos, max - 1, v, 16, 0);
            break; }
        case '%':
            if (pos < max - 1) out[pos++] = '%';
            break;
        default:
            break;
        }
    }
    out[pos] = 0;
    return (int)pos;
}
int snprintf(char *out, size_t max, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(out, max, fmt, ap);
    va_end(ap);
    return r;
}
int __snprintf_chk(char *out, size_t max, int flag, size_t os, const char *fmt, ...) {
    (void)flag; (void)os;
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(out, max, fmt, ap);
    va_end(ap);
    return r;
}
int __vsnprintf_chk(char *out, size_t max, int flag, size_t os, const char *fmt, va_list ap) {
    (void)flag; (void)os;
    return vsnprintf(out, max, fmt, ap);
}
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f) {
    (void)p; (void)sz; (void)n; (void)f;
    return 0;
}
FILE *stdout;
int fputs(const char *s, FILE *f) {
    (void)f;
    if (mini_puts_hook) mini_puts_hook(s);
    return 0;
}
