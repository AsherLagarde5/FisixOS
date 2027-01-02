/* See fisix_printf.h for license / origin note. */
#include "fisix_printf.h"

static void out_char(char *buf, size_t size, size_t *pos, char c) {
    if (*pos + 1 < size) buf[*pos] = c;
    (*pos)++;
}

static void out_str(char *buf, size_t size, size_t *pos, const char *s,
                    int width) {
    size_t len = 0;
    if (!s) s = "(null)";
    /* Field width pads with spaces, like the numeric path;
       the '0' flag does not apply to strings. */
    while (s[len]) len++;
    while ((size_t)width > len) { out_char(buf, size, pos, ' '); width--; }
    while (*s) out_char(buf, size, pos, *s++);
}

static void out_uint(char *buf, size_t size, size_t *pos, unsigned long long v,
                     int base, int upper, int width, int zero_pad) {
    char tmp[32];
    int i = 0, pad;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0) tmp[i++] = '0';
    while (v) { tmp[i++] = digits[v % (unsigned)base]; v /= (unsigned)base; }
    pad = width - i;
    if (pad < 0) pad = 0;
    if (!zero_pad) while (pad-- > 0) out_char(buf, size, pos, ' ');
    else while (pad-- > 0) out_char(buf, size, pos, '0');
    while (i > 0) out_char(buf, size, pos, tmp[--i]);
}

static void out_int(char *buf, size_t size, size_t *pos, long long v,
                    int width, int zero_pad) {
    if (v < 0) {
        out_char(buf, size, pos, '-');
        if (width > 0) width--;
        /* -(v+1)+1, not -v: negating LLONG_MIN is signed-overflow UB. */
        out_uint(buf, size, pos, (unsigned long long)(-(v + 1)) + 1, 10, 0, width, zero_pad);
    } else {
        out_uint(buf, size, pos, (unsigned long long)v, 10, 0, width, zero_pad);
    }
}

int fisix_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    size_t pos = 0;
    if (!buf || size == 0) return 0;
    buf[0] = '\0';
    while (fmt && *fmt) {
        if (*fmt != '%') { out_char(buf, size, &pos, *fmt++); continue; }
        fmt++;
        {
            int width = 0, zero_pad = 0, longs = 0;
            if (*fmt == '0') { zero_pad = 1; fmt++; }
            /* Saturate the width: a long digit run ("%9999999999d")
               would overflow int in width * 10 (signed-overflow UB)
               and could wrap to a negative width. Cap accumulation
               well past any real field width; remaining digits are
               still consumed so the conversion spec parses. */
            while (*fmt >= '0' && *fmt <= '9') { if (width < 100000) width = width * 10 + (*fmt - '0'); fmt++; }
            if (*fmt == 'l') { longs = 1; fmt++; if (*fmt == 'l') { longs = 2; fmt++; } }
            switch (*fmt) {
                case 'd': case 'i':
                    if (longs == 2) out_int(buf, size, &pos, va_arg(ap, long long), width, zero_pad);
                    else if (longs == 1) out_int(buf, size, &pos, va_arg(ap, long), width, zero_pad);
                    else out_int(buf, size, &pos, va_arg(ap, int), width, zero_pad);
                    break;
                case 'u':
                    if (longs == 2) out_uint(buf, size, &pos, va_arg(ap, unsigned long long), 10, 0, width, zero_pad);
                    else if (longs == 1) out_uint(buf, size, &pos, va_arg(ap, unsigned long), 10, 0, width, zero_pad);
                    else out_uint(buf, size, &pos, va_arg(ap, unsigned int), 10, 0, width, zero_pad);
                    break;
                case 'x':
                    if (longs == 2) out_uint(buf, size, &pos, va_arg(ap, unsigned long long), 16, 0, width, zero_pad);
                    else if (longs == 1) out_uint(buf, size, &pos, va_arg(ap, unsigned long), 16, 0, width, zero_pad);
                    else out_uint(buf, size, &pos, va_arg(ap, unsigned int), 16, 0, width, zero_pad);
                    break;
                case 'X':
                    if (longs == 2) out_uint(buf, size, &pos, va_arg(ap, unsigned long long), 16, 1, width, zero_pad);
                    else if (longs == 1) out_uint(buf, size, &pos, va_arg(ap, unsigned long), 16, 1, width, zero_pad);
                    else out_uint(buf, size, &pos, va_arg(ap, unsigned int), 16, 1, width, zero_pad);
                    break;
                case 's':
                    out_str(buf, size, &pos, va_arg(ap, const char *), width);
                    break;
                case 'c':
                    while (width > 1) { out_char(buf, size, &pos, ' '); width--; }
                    out_char(buf, size, &pos, (char)va_arg(ap, int));
                    break;
                case 'p': {
                    unsigned long long v =
                        (unsigned long long)va_arg(ap, void *);
                    unsigned long long t = v;
                    int total = 3; /* "0x" plus at least one digit */
                    while (t >= 16) { total++; t >>= 4; }
                    /* Field width applies to %p too: spaces go
                       before the prefix, '0' padding after it. */
                    if (!zero_pad)
                        while (width > total) { out_char(buf, size, &pos, ' '); width--; }
                    out_str(buf, size, &pos, "0x", 0);
                    if (zero_pad)
                        while (width > total) { out_char(buf, size, &pos, '0'); width--; }
                    out_uint(buf, size, &pos, v, 16, 0, 0, 0);
                    break;
                }
                case '%':
                    out_char(buf, size, &pos, '%');
                    break;
                case '\0':
                    goto done;
                default:
                    out_char(buf, size, &pos, '%');
                    out_char(buf, size, &pos, *fmt);
                    break;
            }
            if (*fmt) fmt++;
        }
    }
done:
    if (pos < size) buf[pos] = '\0';
    else buf[size - 1] = '\0';
    return (int)pos;
}

int fisix_snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    int r;
    va_start(ap, fmt);
    r = fisix_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}
