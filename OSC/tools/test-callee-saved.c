/* Callee-saved register test for Flame.
 * Puts a sentinel in the one callee-saved register Flame's Go
 * trampoline cannot save itself (Go reserves it as its goroutine
 * register: x28 on AArch64, x27 on RISC-V 64, and rbx on x86-64
 * as the control), calls print, then checks the sentinel survived.
 * Returns 0 if it survived, 1 if the trampoline clobbered it.
 * Build per arch with the matching gcc + fse-*.ld + make_fse.py
 * --arch, then run under that arch's Flame-Go binary.
 */
#include "../boot/fse.h"

int fse_main(fisix_api_t *api) {
#if defined(__aarch64__)
    register unsigned long s __asm__("x28") = 0x1122334455667788UL;
#elif defined(__riscv)
    register unsigned long s __asm__("x27") = 0x1122334455667788UL;
#elif defined(__x86_64__)
    register unsigned long s __asm__("rbx") = 0x1122334455667788UL;
#else
    register unsigned long s = 0x1122334455667788UL;
#endif
    api->print("sentinel test");
    api->print_newline();
    api->print_u64((unsigned long)s);
    api->print_newline();
    return (unsigned long)s == 0x1122334455667788UL ? 0 : 1;
}
