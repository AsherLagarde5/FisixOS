#!/bin/bash
# make_iso.sh: build a bootable AArch64 UEFI ISO carrying fx86.
# Layout: El Torito EFI boot image (FAT with /EFI/BOOT/BOOTAA64.EFI)
# plus the translator binaries and sources for inspection.
set -e
cd "$(dirname "$0")/.."
make uefi

rm -rf iso_root fx86.iso
mkdir -p iso_root/EFI/BOOT

# 16 MiB FAT EFI system partition image.
rm -f iso_root/efi.img
mformat -i iso_root/efi.img -C -T 32768 -h 1 -s 32 ::
mmd -i iso_root/efi.img ::/EFI
mmd -i iso_root/efi.img ::/EFI/BOOT
mcopy -i iso_root/efi.img uefi/BOOTAA64.EFI ::/EFI/BOOT/BOOTAA64.EFI

# Payload files visible on the ISO (not booted, for inspection).
cp uefi/BOOTAA64.EFI iso_root/
# Also place the loader where UEFI firmware looks on a CD/DVD:
# \EFI\BOOT\BOOTAA64.EFI on the ISO9660 filesystem itself.
mkdir -p iso_root/EFI/BOOT
cp uefi/BOOTAA64.EFI iso_root/EFI/BOOT/BOOTAA64.EFI
cp fx86-aarch64 iso_root/ 2>/dev/null || true
cp fx86 iso_root/ 2>/dev/null || true
cp README.md iso_root/ 2>/dev/null || true
mkdir -p iso_root/tests
cp tests/*.bin iso_root/tests/ 2>/dev/null || true
cp tests/*.efi iso_root/tests/ 2>/dev/null || true

xorriso -as mkisofs -o fx86.iso -V "FX86" \
    -e efi.img -no-emul-boot \
    iso_root

ls -la fx86.iso
echo "ISO built: fx86.iso"
echo "Boot it with (note: -m 4096 and an explicit scsi-cd drive -- with"
echo "-m 512 / plain -cdrom the firmware fails to load the El Torito image):"
echo "  qemu-system-aarch64 -machine virt -cpu cortex-a57 -m 4096 \\"
echo "    -bios /usr/share/qemu-efi-aarch64/QEMU_EFI.fd \\"
echo "    -drive file=fx86.iso,format=raw,if=none,media=cdrom,readonly=on,id=cdrom \\"
echo "    -device virtio-scsi-pci,id=scsi -device scsi-cd,drive=cdrom,bus=scsi.0 -nographic"
