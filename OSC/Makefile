CC        ?= x86_64-linux-gnu-gcc
LD        ?= ld.lld
OBJCOPY   ?= objcopy
QEMU      ?= qemu-system-x86_64

OVMF_CODE ?= $(firstword $(wildcard /usr/share/OVMF/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/edk2/x64/OVMF_CODE.4m.fd))
OVMF_VARS_TEMPLATE ?= $(firstword $(wildcard /usr/share/OVMF/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/edk2/x64/OVMF_VARS.4m.fd))

CFLAGS    = -ffreestanding -O2 -Wall -Wextra -m64 -mno-red-zone \
            -fno-stack-protector -fpic -fshort-wchar \
            -Iboot -Ikernel -Ikernel/drivers -Ikernel/drivers/system \
            -Ithird_party/lvgl -Ithird_party/lvgl/src \
            -I/usr/include/efi -I/usr/include/efi/x86_64 \
            $(EXTRA_CFLAGS)
# Extra flags from build.sh (Rebound OS options). Empty by default.
EXTRA_CFLAGS ?=

# === Rebound OS build options (see build.sh and docs/REBOUND-OS.md) ===
# FISIX_NO_LINUX_SUPPORT=1: runtime-disable Linux ELF/.deb support
#   (deb command, GUI bridge, embedded .deb install, ring-3 ELF
#   loader all refuse; the deb/ring3 code stays compiled in
#   because ring-3's ELF loader shares it -- see docs).
# FISIX_NO_DOS_SUPPORT=1: drop Caramel DOS emulation (caramel.c
#   has no callers outside itself, so it is simply not compiled).
# FISIX_NO_INTERNET_DRIVER=1: drop the e1000 driver + net.c.
# FISIX_LBAE=1: build the Linux Based Advanced Environment
#   (kernel/drivers/lbae.c): Debian .deb environment on the
#   existing deb.c path with KDE Plasma as the default desktop
#   session definition. Default off; the base build does not
#   compile or depend on lbae.c at all. Plasma does not run
#   yet -- the session falls back to the LVGL desktop with the
#   blocker logged. See docs/LBAE.md.
FISIX_NO_LINUX_SUPPORT ?= 0
FISIX_NO_DOS_SUPPORT ?= 0
FISIX_NO_INTERNET_DRIVER ?= 0
FISIX_LBAE ?= 0
ifeq ($(FISIX_LBAE),1)
CFLAGS += -DFISIX_LBAE=1
endif
# ISO volume label: "FISIXOS" normally, "REBOUND" for --mobile.
ISO_LABEL ?= FISIXOS

# === Safety gate for `make death` (Asher, 2026-12-07) ===
# `make death` is a joke/prank target that loops forever creating
# MWAHAHA_*.txt files. It is DISABLED by default so it can't run
# by accident. To run it, edit this line in this Makefile and set
# DEATH_ENABLED = 1, then run `make death` again.
DEATH_ENABLED ?= 0

# === LVGL (MIT, v9.3.0, vendored in third_party/lvgl) ===
# LVGL is the UI, permanently baked in (2026-11-19, Asher's call):
# the Win8 Start screen is the shell, there is no build without
# LVGL and no FISIX_USE_LVGL flag any more. The LVGL sources
# are a curated subset (core, software renderer, fonts, the four
# widgets the Start screen uses); platform drivers, image libs,
# demos and examples were NOT vendored.
LVGL_C_SRCS := $(shell find third_party/lvgl/src -name '*.c' 2>/dev/null | grep -v '/arm2d/' | grep -v '/helium/' | grep -v '/neon/')
LVGL_OBJS   := $(LVGL_C_SRCS:.c=.o)

# === Sources ===
KERNEL_C_SRCS   := $(shell find kernel -name '*.c' 2>/dev/null)
KERNEL_ASM_SRCS := $(shell find kernel -name '*.S' 2>/dev/null)
# Rebound OS exclusions (see above): Caramel has no outside
# callers, so it drops out cleanly. e1000/net drop out together
# with the kernel.c call guards (FISIX_NO_INTERNET_DRIVER).
ifeq ($(FISIX_NO_DOS_SUPPORT),1)
KERNEL_C_SRCS := $(filter-out %/caramel.c,$(KERNEL_C_SRCS))
endif
ifeq ($(FISIX_NO_INTERNET_DRIVER),1)
KERNEL_C_SRCS := $(filter-out %/e1000.c %/net.c,$(KERNEL_C_SRCS))
endif
# LBAE is opt-in: without FISIX_LBAE=1 its module is not
# compiled and the base build has no dependency on it.
ifneq ($(FISIX_LBAE),1)
KERNEL_C_SRCS := $(filter-out %/lbae.c,$(KERNEL_C_SRCS))
endif
KERNEL_OBJS     := $(KERNEL_C_SRCS:.c=.o) $(KERNEL_ASM_SRCS:.S=.o) $(LVGL_OBJS) boot/install_image.o
KERNEL_RUNTIME_OBJS := $(filter-out kernel/drivers/eosfs.o kernel/drivers/accounts.o,$(KERNEL_OBJS))

KERNEL_ELF := kernel/kernel.elf
KERNEL_BIN := kernel.bin

EFI_SRC  = boot/efi_main.c
EFI_OBJ  = boot/efi_main.o
EFI_ELF  = EFI/BOOT/BOOTX64.elf
EFI_BIN  = EFI/BOOT/BOOTX64.EFI
# Bootloader modules (2026-12-14): EFI classifier, microkernel +
# servers, BOOTNEXT.JSON, image installer core. mk_servers reuses
# the kernel NVMe/PCI drivers post-ExitBootServices.
BOOTLOADER_OBJS = boot/bootdetect.o boot/microkernel.o boot/bootnext.o boot/mk_servers.o boot/install_image.o kernel/drivers/nvme.o kernel/drivers/pci.o
LOADER_OBJS = $(EFI_OBJ) $(BOOTLOADER_OBJS) kernel/drivers/eosfs.o kernel/drivers/accounts.o kernel/drivers/part.o kernel/drivers/fat.o kernel/drivers/block.o kernel/drivers/bootcfg.o kernel/drivers/ntfs.o
# Installed-only copy: same loader source, Installer menu/command
# compiled out (FISIX_INSTALLED_BUILD=1). The installer writes this
# file to a target disk as EFI/BOOT/BOOTX64.EFI; it is never a copy
# of the running installer. The .BIN name keeps it out of the
# bootloader's *.EFI scan and out of firmware boot search.
INSTALLED_OBJ = boot/efi_main_installed.o
INSTALLED_ELF = EFI/BOOT/INSTALLED.elf
INSTALLED_BIN = EFI/BOOT/INSTAL.BIN
INSTALLED_LOADER_OBJS = $(INSTALLED_OBJ) $(BOOTLOADER_OBJS) kernel/drivers/eosfs.o kernel/drivers/accounts.o kernel/drivers/part.o kernel/drivers/fat.o kernel/drivers/block.o kernel/drivers/bootcfg.o kernel/drivers/ntfs.o

ISO_DIR  = iso
ISO_IMG  = FisixOS.iso
ESP_IMG  = esp.img

.PHONY: all clean iso run run-iso fresh-vars

all: $(EFI_BIN)

kernel: $(KERNEL_BIN)

$(KERNEL_BIN): $(KERNEL_RUNTIME_OBJS) kernel/kernel.ld
	$(CC) -nostdlib -no-pie -Wl,-T,kernel/kernel.ld -o $(KERNEL_ELF) kernel/entry.o $(filter-out kernel/entry.o,$(KERNEL_RUNTIME_OBJS))
	$(OBJCOPY) -O binary $(KERNEL_ELF) $(KERNEL_BIN)
	rm -f $(KERNEL_ELF)

# === Build the EFI application ===
$(EFI_BIN): $(LOADER_OBJS)
	mkdir -p EFI/BOOT
	$(CC) -nostdlib -Wl,-T,efi.ld -o $(EFI_ELF) $(LOADER_OBJS) \
		-Wl,-shared -Wl,-Bsymbolic -Wl,-znocombreloc
	$(OBJCOPY) -I elf64-x86-64 -O efi-app-x86_64 --image-base 0x100000 $(EFI_ELF) $(EFI_BIN) || \
	$(OBJCOPY) --target=efi-app-x86_64 --image-base 0x100000 $(EFI_ELF) $(EFI_BIN)
	rm -f $(EFI_ELF)

$(EFI_OBJ): $(EFI_SRC)
	$(CC) $(CFLAGS) -c $< -o $@

# === Build the installed-only EFI application ===
$(INSTALLED_BIN): $(INSTALLED_LOADER_OBJS)
	mkdir -p EFI/BOOT
	$(CC) -nostdlib -Wl,-T,efi.ld -o $(INSTALLED_ELF) $(INSTALLED_LOADER_OBJS) \
		-Wl,-shared -Wl,-Bsymbolic -Wl,-znocombreloc
	$(OBJCOPY) -I elf64-x86-64 -O efi-app-x86_64 --image-base 0x100000 $(INSTALLED_ELF) $(INSTALLED_BIN) || \
	$(OBJCOPY) --target=efi-app-x86_64 --image-base 0x100000 $(INSTALLED_ELF) $(INSTALLED_BIN)
	rm -f $(INSTALLED_ELF)

$(INSTALLED_OBJ): $(EFI_SRC)
	$(CC) $(CFLAGS) -DFISIX_INSTALLED_BUILD=1 -c $< -o $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

%.o: %.S
	$(CC) $(CFLAGS) -c -x assembler-with-cpp $< -o $@

# === NVRAM Management (for QEMU testing) ===
fresh-vars:
	@if [ -f "$(OVMF_VARS_TEMPLATE)" ]; then \
		cp "$(OVMF_VARS_TEMPLATE)" OVMF_VARS.fd; \
	else \
		dd if=/dev/zero of=OVMF_VARS.fd bs=1M count=64 status=none; \
	fi

# === Create a proper ESP image ===
$(ESP_IMG): $(EFI_BIN) $(KERNEL_BIN) install-image
	dd if=/dev/zero of=$(ESP_IMG) bs=1M count=256 status=none
	mkfs.fat -F 32 $(ESP_IMG)
	mmd -i $(ESP_IMG) ::/EFI
	mmd -i $(ESP_IMG) ::/EFI/BOOT
	mcopy -i $(ESP_IMG) $(EFI_BIN) ::/EFI/BOOT/BOOTX64.EFI
	mmd -i $(ESP_IMG) ::/FISIXOS
	mcopy -i $(ESP_IMG) FISIXOS/INSTALL.IMG ::/FISIXOS/INSTALL.IMG
	mcopy -i $(ESP_IMG) FISIXOS/INSTALL.IMG.sha256 ::/FISIXOS/INSTALL.SHA
	mcopy -i $(ESP_IMG) FISIXOS/PARTITION.IMG ::/FISIXOS/PARTITION.IMG
	mcopy -i $(ESP_IMG) FISIXOS/PARTITION.IMG.sha256 ::/FISIXOS/PARTITION.SHA
	mcopy -i $(ESP_IMG) $(KERNEL_BIN) ::/kernel.bin
	mmd -i $(ESP_IMG) ::/SYSTEM
	mmd -i $(ESP_IMG) ::/SYSTEM/APPS
	mmd -i $(ESP_IMG) ::/SYSTEM/DATA
	mmd -i $(ESP_IMG) ::/SYSTEM/DRIVERS
	mcopy -i $(ESP_IMG) builtin-tools/compiled/clipong.fse ::/SYSTEM/APPS/
	mcopy -i $(ESP_IMG) builtin-tools/compiled/clipong.fse ::/
	printf 'SYSTEM/APPS;SYSTEM/DRIVERS' > PATH.TXT
	mcopy -i $(ESP_IMG) PATH.TXT ::/SYSTEM/PATH.TXT
	rm -f PATH.TXT
	echo "\EFI\BOOT\BOOTX64.EFI" > startup.nsh
	mcopy -i $(ESP_IMG) startup.nsh ::/startup.nsh
	rm -f startup.nsh

# === Create a pure UEFI-bootable ISO (real UEFI firmware; also works in VirtualBox/QEMU) ===
iso: $(ESP_IMG) install-image
	mkdir -p $(ISO_DIR)/EFI/BOOT
	cp $(EFI_BIN) $(ISO_DIR)/EFI/BOOT/BOOTX64.EFI
	cp $(KERNEL_BIN) $(ISO_DIR)/kernel.bin
	dd if=/dev/zero of=$(ISO_DIR)/esp.img bs=1M count=256 status=none
	mkfs.fat -F 32 $(ISO_DIR)/esp.img
	mmd -i $(ISO_DIR)/esp.img ::/EFI
	mmd -i $(ISO_DIR)/esp.img ::/EFI/BOOT
	mcopy -i $(ISO_DIR)/esp.img $(EFI_BIN) ::/EFI/BOOT/BOOTX64.EFI
	mmd -i $(ISO_DIR)/esp.img ::/FISIXOS
	mcopy -i $(ISO_DIR)/esp.img FISIXOS/INSTALL.IMG ::/FISIXOS/INSTALL.IMG
	mcopy -i $(ISO_DIR)/esp.img FISIXOS/INSTALL.IMG.sha256 ::/FISIXOS/INSTALL.SHA
	mcopy -i $(ISO_DIR)/esp.img FISIXOS/PARTITION.IMG ::/FISIXOS/PARTITION.IMG
	mcopy -i $(ISO_DIR)/esp.img FISIXOS/PARTITION.IMG.sha256 ::/FISIXOS/PARTITION.SHA
	mcopy -i $(ISO_DIR)/esp.img $(KERNEL_BIN) ::/kernel.bin
	mmd -i $(ISO_DIR)/esp.img ::/SYSTEM
	mmd -i $(ISO_DIR)/esp.img ::/SYSTEM/APPS
	mmd -i $(ISO_DIR)/esp.img ::/SYSTEM/DATA
	mmd -i $(ISO_DIR)/esp.img ::/SYSTEM/DRIVERS
	mcopy -i $(ISO_DIR)/esp.img builtin-tools/compiled/clipong.fse ::/SYSTEM/APPS/
	mcopy -i $(ISO_DIR)/esp.img builtin-tools/compiled/clipong.fse ::/
	printf 'SYSTEM/APPS;SYSTEM/DRIVERS' > $(ISO_DIR)/PATH.TXT
	mcopy -i $(ISO_DIR)/esp.img $(ISO_DIR)/PATH.TXT ::/SYSTEM/PATH.TXT
	rm -f $(ISO_DIR)/PATH.TXT
	echo "\EFI\BOOT\BOOTX64.EFI" > $(ISO_DIR)/startup.nsh
	mcopy -i $(ISO_DIR)/esp.img $(ISO_DIR)/startup.nsh ::/startup.nsh
	xorriso -as mkisofs \
		-V "$(ISO_LABEL)" \
		-R -J \
		-e esp.img \
		-no-emul-boot \
		-o $(ISO_IMG) \
		$(ISO_DIR)


# === VM TEST-ONLY: Run in QEMU (directory mode) — NOT the real-hardware boot path ===
# The 2 GB sparse test disk exists so the test VM meets the
# 1 GB minimum-storage requirement enforced at boot
# (docs/MINIMUM-REQUIREMENTS.md). Without it, `make run`
# (tiny FAT directory drive) and `make run-iso` (22 MB CD)
# would both be refused for having no disk >= 1 GB.
# Sparse, so it costs almost no real disk space until written.
QEMU_TEST_DISK ?= qemu-test-disk.img
$(QEMU_TEST_DISK):
	dd if=/dev/zero of=$@ bs=1M count=0 seek=2048 status=none
run: $(EFI_BIN) $(KERNEL_BIN) $(QEMU_TEST_DISK) fresh-vars
	cp $(KERNEL_BIN) EFI/kernel.bin
	$(QEMU) -m 512 \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=OVMF_VARS.fd \
		-drive format=raw,file=fat:rw:EFI \
		-hdb $(QEMU_TEST_DISK) \
		-net none

# === VM TEST-ONLY: Run in QEMU (ISO mode) — NOT the real-hardware boot path ===
run-iso: iso $(QEMU_TEST_DISK) fresh-vars
	$(QEMU) -m 512 \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=OVMF_VARS.fd \
		-cdrom $(ISO_IMG) \
		-hdb $(QEMU_TEST_DISK) \
		-boot d \
		-net none

# === Bootloader targets (2026-12-14) ===
# make bootloader: only the normal FisixOS bootloader.
# make multiboot-bootloader: specialized standalone Linux +
#   Windows (+ Haiku/Android-x86/LiberNT/macOS OpenCore)
#   multiboot bootloader, EFI/BOOT/MULTIBOOT.EFI.
# make install-image: prebuilt INSTALL.IMG + PARTITION.IMG
#   (+ .sha256 sidecars) under FISIXOS/; payload is the
#   installed-only bootloader + kernel + clipong.fse only.
#   Images are build artifacts, never pushed to GitHub.
# make host-tests: classifier/microkernel/installer host tests.
.PHONY: bootloader multiboot-bootloader install-image host-tests help default
# make default / ./build default: ISO with the default flags
# (lbae/default-flags.conf): LBAE Linux-based environment
# (Debian-derived) with KDE Plasma preinstalled, proot, apt,
# full Linux CLI, FisixOS tools on top, installer in the boot
# menu. Rootfs/ISO payloads are build artifacts, never pushed.
# Needs root for debootstrap/chroot. See docs/LBAE.md.
default: iso
	python3 lbae/build_default.py

bootloader: $(EFI_BIN)
	@echo "Normal FisixOS bootloader: $(EFI_BIN)"

MULTIBOOT_OBJ = boot/efi_main_multiboot.o
MULTIBOOT_ELF = EFI/BOOT/MULTIBOOT.elf
MULTIBOOT_BIN = EFI/BOOT/MULTIBOOT.EFI
$(MULTIBOOT_OBJ): $(EFI_SRC)
	$(CC) $(CFLAGS) -DFISIX_MULTIBOOT_BOOTLOADER=1 -c $< -o $@
$(MULTIBOOT_BIN): $(MULTIBOOT_OBJ) $(BOOTLOADER_OBJS) kernel/drivers/eosfs.o kernel/drivers/accounts.o kernel/drivers/part.o kernel/drivers/fat.o kernel/drivers/block.o kernel/drivers/bootcfg.o kernel/drivers/ntfs.o
	mkdir -p EFI/BOOT
	$(CC) -nostdlib -Wl,-T,efi.ld -o $(MULTIBOOT_ELF) $^ \
		-Wl,-shared -Wl,-Bsymbolic -Wl,-znocombreloc
	$(OBJCOPY) -I elf64-x86-64 -O efi-app-x86_64 --image-base 0x100000 $(MULTIBOOT_ELF) $(MULTIBOOT_BIN) || \
	$(OBJCOPY) --target=efi-app-x86_64 --image-base 0x100000 $(MULTIBOOT_ELF) $(MULTIBOOT_BIN)
	rm -f $(MULTIBOOT_ELF)
multiboot-bootloader: $(MULTIBOOT_BIN)
	@echo "Specialized multiboot bootloader: $(MULTIBOOT_BIN)"

install-image: $(INSTALLED_BIN) $(KERNEL_BIN)
	mkdir -p FISIXOS
	printf '\\EFI\\BOOT\\BOOTX64.EFI\n' > FISIXOS/startup.nsh
	python3 tools/make_install_image.py \
		--out FISIXOS/INSTALL.IMG \
		--partition-out FISIXOS/PARTITION.IMG \
		--efi $(INSTALLED_BIN) --kernel $(KERNEL_BIN) \
		--startup FISIXOS/startup.nsh \
		--add builtin-tools/compiled/clipong.fse:CLIPONG.FSE
	python3 tools/make_install_image.py --verify FISIXOS/INSTALL.IMG
	python3 tools/make_install_image.py --verify FISIXOS/PARTITION.IMG

host-tests:
	cc -std=c99 -Wall -Wextra -Iboot -o /tmp/bootdetect_host_test tools/bootdetect_host_test.c boot/bootdetect.c
	/tmp/bootdetect_host_test
	cc -std=c99 -Wall -Wextra -Iboot -o /tmp/microkernel_host_test tools/microkernel_host_test.c boot/microkernel.c boot/bootnext.c
	/tmp/microkernel_host_test
	cc -std=c99 -Wall -Wextra -Iboot -o /tmp/install_image_host_test tools/install_image_host_test.c boot/install_image.c
	/tmp/install_image_host_test
	python3 tools/test_make_install_image.py

help:
	@echo "make              normal FisixOS bootloader (EFI/BOOT/BOOTX64.EFI)"
	@echo "make bootloader   only the normal FisixOS bootloader"
	@echo "make multiboot-bootloader  specialized Linux/Windows multiboot bootloader"
	@echo "make install-image  INSTALL.IMG + PARTITION.IMG installer images"
	@echo "make host-tests   bootloader classifier/microkernel/installer tests"
	@echo "make kernel       kernel.bin"
	@echo "make iso          bootable ISO with installer images"
	@echo "make default      default-flags ISO: LBAE Debian-based env + KDE Plasma + installer (./build default)"
	@echo "See docs/BOOTLOADER.md"

clean:
	rm -rf EFI $(ISO_DIR) $(ISO_IMG) $(ESP_IMG) OVMF_VARS.fd \
	       $(KERNEL_OBJS) $(EFI_OBJ) $(INSTALLED_OBJ) $(EFI_ELF) $(INSTALLED_ELF) $(KERNEL_ELF) $(KERNEL_BIN)

death:
	@if [ "$(DEATH_ENABLED)" != "1" ]; then \
		echo "make death is DISABLED for safety."; \
		echo "To enable it, edit this Makefile and set DEATH_ENABLED = 1,"; \
		echo "then run 'make death' again."; \
		echo "It loops forever creating MWAHAHA_*.txt files with EVILTEXT."; \
		exit 1; \
	fi
	@echo "You have been terminatered."
	@while true; do \
		randstr=$$(tr -dc 'A-Za-z0-9' </dev/urandom | head -c 12); \
		echo "EVILTEXT" > "MWAHAHA_$${randstr}.txt"; \
	done