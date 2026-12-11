/* Linker script for RISC-V 64 .fse programs. Base is load address
 * + header. Same layout as tools/fse.ld (the layout is arch
 * neutral); only the toolchain differs: build with
 * riscv64-linux-gnu-gcc and make_fse.py --arch riscv64. */
ENTRY(fse_main)
SECTIONS {
  . = 0x300000;
  .text : { *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) }
  .bss : { *(.bss*) *(COMMON) }
}
