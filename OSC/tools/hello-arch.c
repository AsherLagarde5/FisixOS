/* Hello .fse for AArch64 (and RISC-V 64): same API, same file
 * layout, only the machine code and the calling convention differ.
 * Build:
 *   aarch64-linux-gnu-gcc -ffreestanding -nostdlib -fno-stack-protector \
 *     -Wl,-T,tools/fse-aarch64.ld -Wl,--build-id=none \
 *     -o hello-aarch64.elf tools/hello-arch.c
 *   python3 tools/make_fse.py --arch aarch64 \
 *     --triple aarch64-linux-gnu- hello-aarch64.elf hello-aarch64.fse
 * RISC-V: same with riscv64-linux-gnu-gcc, fse-riscv64.ld,
 * --arch riscv64, --triple riscv64-linux-gnu-.
 */
#include "../boot/fse.h"

int fse_main(fisix_api_t *api) {
    api->print("Hello from FisixOS, from C on AArch64/RISC-V!");
    api->print_newline();
    api->print("Built with gcc, freestanding, custom .fse target.");
    api->print_newline();
    api->print_u64(42);
    api->print_newline();
    return 0;
}
