# FisixOS x86_64 -> ARM64 translator (fx86)
# Separate module; see README.md. Builds:
#   - fx86 for the build host (x86_64: translate+log, interp execution)
#   - fx86-aarch64 (ARM64 Linux binary, run under qemu-aarch64)
#   - bare-metal AArch64 kernel (baremetal/fx86_kernel.elf) for
#     qemu-system-aarch64 -machine virt (no OS needed)
#   - UEFI app + bootable ISO (uefi/BOOTAA64.EFI, fx86.iso)
CC_HOST  := gcc
CC_ARM   := aarch64-linux-gnu-gcc
AS_ARM   := aarch64-linux-gnu-as
OBJ_ARM  := aarch64-linux-gnu-objdump
CFLAGS   := -O2 -Wall -Wextra -Wno-unused-parameter -std=c11 -Isrc
SRC_CORE := src/core.c src/decode.c src/arm64_emit.c src/translate.c \
            src/pe_loader.c src/uefi_guest.c
SRC_MAIN := src/main.c

.PHONY: all host arm tests check-encodings baremetal uefi iso clean

all: host arm

host: fx86
fx86: $(SRC_CORE) $(SRC_MAIN)
	$(CC_HOST) $(CFLAGS) -o $@ $(SRC_CORE) $(SRC_MAIN)

arm: fx86-aarch64
fx86-aarch64: $(SRC_CORE) $(SRC_MAIN) src/trampoline.S
	$(CC_ARM) $(CFLAGS) -o $@ $(SRC_CORE) $(SRC_MAIN) src/trampoline.S

# Test programs: x86 flat binaries assembled with GNU as.
TESTS := tests/test1_sum.bin tests/test2_hello.bin tests/test3_call.bin \
         tests/test4_logic.bin tests/test5_imul_movzx.bin \
         tests/test6_pe.bin tests/test7_paging.bin \
         tests/test8_pagefault.bin tests/test9_timer.bin \
         tests/test10_pf.bin
tests: $(TESTS) tests/test6_pe.efi
tests/%.bin: tests/%.s
	as --64 -o tests/$*.o $<
	objcopy -O binary tests/$*.o $@

# test6 is a real x86_64 UEFI PE, built from its flat binary.
tests/test6_pe.efi: tests/test6_pe.bin scripts/make_test_pe.py
	python3 scripts/make_test_pe.py tests/test6_pe.bin tests/test6_pe.efi

# Verify every emitter encoding against aarch64 gas output.
check-encodings: tests/check_encodings
tests/check_encodings: tests/check_encodings.c src/arm64_emit.c src/fx86.h
	$(CC_HOST) $(CFLAGS) -o $@ tests/check_encodings.c src/arm64_emit.c
	./tests/check_encodings > tests/check_encodings.out
	$(AS_ARM) -o tests/ref_enc.o tests/ref_enc.s
	$(OBJ_ARM) -d tests/ref_enc.o > tests/ref_enc.dis
	python3 tests/compare_encodings.py tests/check_encodings.out tests/ref_enc.dis

baremetal: baremetal/fx86_kernel.elf
baremetal/test1_bin.h: tests/test1_sum.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test1_sum.bin baremetal/test1_bin.h test1_sum
baremetal/test2_bin.h: tests/test2_hello.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test2_hello.bin baremetal/test2_bin.h test2_hello
baremetal/test3_bin.h: tests/test3_call.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test3_call.bin baremetal/test3_bin.h test3_call
baremetal/test4_bin.h: tests/test4_logic.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test4_logic.bin baremetal/test4_bin.h test4_logic
baremetal/test5_bin.h: tests/test5_imul_movzx.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test5_imul_movzx.bin baremetal/test5_bin.h test5_imul_movzx
baremetal/test6_bin.h: tests/test6_pe.efi scripts/bin2h.py
	python3 scripts/bin2h.py tests/test6_pe.efi baremetal/test6_bin.h test6_pe
baremetal/test7_bin.h: tests/test7_paging.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test7_paging.bin baremetal/test7_bin.h test7_paging
baremetal/test8_bin.h: tests/test8_pagefault.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test8_pagefault.bin baremetal/test8_bin.h test8_pagefault
baremetal/test9_bin.h: tests/test9_timer.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test9_timer.bin baremetal/test9_bin.h test9_timer
baremetal/test10_bin.h: tests/test10_pf.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test10_pf.bin baremetal/test10_bin.h test10_pf
baremetal/fx86_kernel.elf: $(SRC_CORE) baremetal/start.S baremetal/baremetal.c baremetal/link.ld src/trampoline.S $(TESTS) baremetal/test1_bin.h baremetal/test2_bin.h baremetal/test3_bin.h baremetal/test4_bin.h baremetal/test5_bin.h baremetal/test6_bin.h baremetal/test7_bin.h baremetal/test8_bin.h baremetal/test9_bin.h baremetal/test10_bin.h
	$(CC_ARM) $(CFLAGS) -ffreestanding -nostdlib -fno-stack-protector -D_FORTIFY_SOURCE=0 -mgeneral-regs-only -Isrc \
		-T baremetal/link.ld -o $@ \
		$(SRC_CORE) baremetal/baremetal.c baremetal/start.S src/trampoline.S
	$(OBJ_ARM) -d $@ > baremetal/fx86_kernel.dis

uefi: uefi/BOOTAA64.EFI
uefi/test1_bin.h: tests/test1_sum.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test1_sum.bin uefi/test1_bin.h test1_sum
uefi/test2_bin.h: tests/test2_hello.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test2_hello.bin uefi/test2_bin.h test2_hello
uefi/test3_bin.h: tests/test3_call.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test3_call.bin uefi/test3_bin.h test3_call
uefi/test4_bin.h: tests/test4_logic.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test4_logic.bin uefi/test4_bin.h test4_logic
uefi/test5_bin.h: tests/test5_imul_movzx.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test5_imul_movzx.bin uefi/test5_bin.h test5_imul_movzx
uefi/test6_bin.h: tests/test6_pe.efi scripts/bin2h.py
	python3 scripts/bin2h.py tests/test6_pe.efi uefi/test6_bin.h test6_pe
uefi/test7_bin.h: tests/test7_paging.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test7_paging.bin uefi/test7_bin.h test7_paging
uefi/test8_bin.h: tests/test8_pagefault.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test8_pagefault.bin uefi/test8_bin.h test8_pagefault
uefi/test9_bin.h: tests/test9_timer.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test9_timer.bin uefi/test9_bin.h test9_timer
uefi/test10_bin.h: tests/test10_pf.bin scripts/bin2h.py
	python3 scripts/bin2h.py tests/test10_pf.bin uefi/test10_bin.h test10_pf
# Freestanding UEFI app: link a non-PIC ELF, then objcopy to PE/COFF.
# (This ld's --oformat pei backend hits a BFD assertion on any
# AArch64 input, even hello-world; the objcopy route works.)
# Non-PIC AArch64 code is PC-relative, but the image still contains
# absolute pointers baked into .rodata/.data (pointer tables such as
# tests[] and uefi_plat, string-pointer tables in the decoder). The
# PE has no .reloc section, so link the ELF AT the address the
# firmware will load it at (ImageBase 0x100000000 + RVA), making
# every baked-in pointer correct at runtime. The loader places the
# image at ImageBase (verified: fault PCs land at 0x10040xxxx).
# -mgeneral-regs-only because the firmware does not enable FP/SIMD
# for us.
uefi/BOOTAA64.EFI: $(SRC_CORE) uefi/uefi_main.c uefi/mini_stdio.c uefi/uefi.h uefi/mini_stdio.h src/trampoline.S $(TESTS) uefi/test1_bin.h uefi/test2_bin.h uefi/test3_bin.h uefi/test4_bin.h uefi/test5_bin.h uefi/test6_bin.h uefi/test7_bin.h uefi/test8_bin.h uefi/test9_bin.h uefi/test10_bin.h
	$(CC_ARM) $(CFLAGS) -ffreestanding -nostdlib -fno-stack-protector -D_FORTIFY_SOURCE=0 -mgeneral-regs-only -fno-pic -Isrc -Iuefi -c $(SRC_CORE) uefi/uefi_main.c uefi/mini_stdio.c src/trampoline.S
	aarch64-linux-gnu-ld -Ttext=0x1004000f0 -e efi_main -o uefi/BOOTAA64.elf core.o decode.o arm64_emit.o translate.o pe_loader.o uefi_guest.o uefi_main.o mini_stdio.o trampoline.o
	aarch64-linux-gnu-objcopy -O pei-aarch64-little -R .comment -R .eh_frame uefi/BOOTAA64.elf $@
	python3 scripts/patch_pe_subsystem.py $@ 10 0x100000000
	rm -f core.o decode.o arm64_emit.o translate.o pe_loader.o uefi_guest.o uefi_main.o mini_stdio.o trampoline.o
	aarch64-linux-gnu-objdump -p $@ | grep -iE "Subsystem|Machine|Entry|ImageBase" | head -8 || true

iso: uefi/BOOTAA64.EFI
	./scripts/make_iso.sh

clean:
	rm -f fx86 fx86-aarch64 $(TESTS) tests/test6_pe.efi tests/*.o
	rm -f tests/check_encodings tests/check_encodings.out tests/ref_enc.o tests/ref_enc.dis
	rm -f baremetal/fx86_kernel.elf baremetal/fx86_kernel.dis
	rm -f uefi/BOOTAA64.EFI uefi/test1_bin.h fx86.iso
	rm -rf iso_root
