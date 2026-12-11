/* fisix_libc.h - minimal freestanding libc for the FisixOS kernel.
 *
 * FisixOS is freestanding: there is no hosted libc, and before
 * this file each driver rolled its own byte-loop helpers
 * (ring3.c had r3_memset/r3_memcpy/r3_strlen/r3_strcpy/
 * r3_strcat, fat.c had f_memcpy, the xz decoder had its own
 * memeq/memzero). This header gathers the string/memory helpers
 * in one place so new kernel code uses them instead of adding
 * another private copy.
 *
 * Two notes on scope:
 *   - The plain C names (memcpy, memset, ...) are NOT defined
 *     here. They already exist in the kernel, defined by the
 *     .deb loader (kernel/drivers/deb.c, which also explains
 *     why: GCC emits calls to them). fisix_libc.c deliberately
 *     does not redefine them, so there is exactly one
 *     definition of each in the tree. Moving deb.c's six shims
 *     (memcpy, memset, memmove, strlen, memcmp, strchr) into
 *     this file is the obvious follow-up, but deb.c is Asher's
 *     active unpushed work, so that move waits for his call.
 *     New kernel code should call the fisix_* names.
 *   - Host-test builds (FISIX_HOST_TEST) compile this file
 *     against the host libc for the test harness only; the
 *     fisix_* names never collide with it.
 *
 * Semantics follow the C standard where the function is a
 * standard one; the exceptions are documented on the function.
 * NULL handling: like the standard, passing NULL with a
 * non-zero length (or a NULL string) is undefined, except
 * where noted. All of these are byte loops: no SIMD, no word
 * tricks, no hidden calls. They are safe to call before the
 * heap exists (they never allocate) and from any context that
 * may already call a plain loop.
 *
 * NOT here (yet): formatted output (see lib/fisix_printf.h),
 * ctype helpers, qsort/bsearch, time, and anything that needs
 * a heap (strdup lives in lib/fisix_heap.h).
 */
#ifndef FISIX_LIBC_H
#define FISIX_LIBC_H

#include <stddef.h>
#include <stdint.h>

/* --- memory --- */
void *fisix_memset(void *dst, int v, size_t n);
void *fisix_memcpy(void *dst, const void *src, size_t n);
/* Overlap-safe in either direction (unlike memcpy). */
void *fisix_memmove(void *dst, const void *src, size_t n);
int fisix_memcmp(const void *a, const void *b, size_t n);
void *fisix_memchr(const void *s, int c, size_t n);

/* --- strings --- */
size_t fisix_strlen(const char *s);
size_t fisix_strnlen(const char *s, size_t max);
char *fisix_strcpy(char *dst, const char *src);
char *fisix_strncpy(char *dst, const char *src, size_t n);
int fisix_strcmp(const char *a, const char *b);
int fisix_strncmp(const char *a, const char *b, size_t n);
char *fisix_strcat(char *dst, const char *src);
char *fisix_strncat(char *dst, const char *src, size_t n);
char *fisix_strchr(const char *s, int c);
char *fisix_strrchr(const char *s, int c);
char *fisix_strstr(const char *hay, const char *needle);
/* BSD strlcpy/strlcat: copy at most cap-1 bytes, always
 * NUL-terminate when cap > 0. Return value is the length of
 * the string they TRIED to create (strlen(src) / strlen(dst)
 * + strlen(src)), so truncation is detectable as
 * return >= cap. This is what ring3.c's old r3_strcpy /
 * r3_strcat did; the names are now shared. */
size_t fisix_strlcpy(char *dst, const char *src, size_t cap);
size_t fisix_strlcat(char *dst, const char *src, size_t cap);

/* --- numbers --- */
/* strtol/strtoul, base 0/2..36. Skips leading whitespace,
 * accepts an optional sign, honours 0x (hex) and leading 0
 * (octal) when base is 0. *end points at the first unconsumed
 * character (or at s when nothing parsed). On overflow the
 * result clamps to LONG_MIN/LONG_MAX / ULONG_MAX; there is no
 * errno in the kernel, so callers that care must check *end
 * and the clamp. */
long fisix_strtol(const char *s, char **end, int base);
unsigned long fisix_strtoul(const char *s, char **end, int base);
int fisix_atoi(const char *s);

#endif
