# FisixOS ARM64 port -- SEPARATE from the x86_64 build.
# This Makefile does not touch ../Makefile, ../kernel.c, or any
# x86 kernel file. It builds a bare -kernel binary for
# qemu-system-aarch64 -machine virt (QEMU virt only). The A10
# layer (a10*.c) is compiled in for identification/status, but
# the A10 hardware path is not booted here -- see README.md.
# Reuses FisixOS's own freestanding fisix_printf from
# ../kernel/lib (compiled here, not copied).
CC := aarch64-linux-gnu-gcc
OBJCOPY := aarch64-linux-gnu-objcopy
CFLAGS = -ffreestanding -O2 -Wall -Wextra -fno-stack-protector -fno-asynchronous-unwind-tables -mgeneral-regs-only -march=armv8-a -I../kernel/lib
SRCS = entry_arm.S vectors_arm.S arm_kernel.c uart_pl011.c cpu_arm.c gic.c timer.c exception.c fdt.c kprintf.c mem_arm.c shell_arm.c a10.c a10_uart.c a10_aic.c
OBJS = $(SRCS:.c=.o)
OBJS := $(OBJS:.S=.o)
OBJS += fisix_printf.o

all: kernel_arm.bin

kernel_arm.elf: $(OBJS) kernel_arm.ld
	$(CC) -nostdlib -no-pie -Wl,--build-id=none -Wl,-T,kernel_arm.ld -o $@ $(OBJS)

kernel_arm.bin: kernel_arm.elf
	# Strip non-load sections so the raw image starts with _start
	# at 0x40080000 (a .note section before .text would be executed
	# as code when QEMU loads the raw binary).
	$(OBJCOPY) -O binary -R .comment -R .note.gnu.build-id $< $@
	ls -l kernel_arm.elf kernel_arm.bin

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

%.o: %.S
	$(CC) $(CFLAGS) -c $< -o $@

fisix_printf.o: ../kernel/lib/fisix_printf.c ../kernel/lib/fisix_printf.h
	$(CC) $(CFLAGS) -c $< -o $@

# QEMU boot test: builds, boots under QEMU virt, drives the
# shell with test_qemu.py, and leaves the full log at
# qemu_arm64.log. Exits non-zero if any check fails.
test: kernel_arm.bin
	python3 test_qemu.py

# Interactive run (Ctrl-A X to quit QEMU). -serial stdio (not
# mon:stdio) so typed input reaches the guest UART, not the monitor.
run: kernel_arm.bin
	qemu-system-aarch64 -machine virt -cpu cortex-a57 -m 512 -nographic -serial stdio -monitor none -kernel kernel_arm.bin

clean:
	rm -f $(OBJS) kernel_arm.elf kernel_arm.bin

.PHONY: all clean test run
