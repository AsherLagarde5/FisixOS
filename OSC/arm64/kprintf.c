/* FisixOS ARM64 formatted output (PL011 UART).
 * License: GPLv2 (see ../../LICENSE).
 * Reuses FisixOS's own freestanding fisix_vsnprintf from
 * ../kernel/lib -- the same formatter the x86 kernel uses.
 * No libc, no new code copied from anywhere else.
 */
#include "kprintf.h"
#include "uart_pl011.h"
#include "fisix_printf.h"

void kprintf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    fisix_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    uart_pl011_puts(buf);
}
