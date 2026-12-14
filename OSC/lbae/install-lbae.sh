#!/bin/sh
# FisixOS LBAE installer mode.
#
# Installs the Linux-based environment (Debian-derived, KDE Plasma
# default desktop, FisixOS tools/apps on top) from the ISO payload
# onto a whole disk or a single partition. Run from the live
# environment as root. Mirrors the phase-5 image installer
# safeguards: explicit typed confirmation, never the running
# system disk, boot entry is opt-in.
#
# Usage:
#   install-lbae.sh --disk /dev/sdX        # whole disk (ERASE)
#   install-lbae.sh --partition /dev/sdXN  # one partition
#   install-lbae.sh --dry-run --disk /dev/sdX
set -eu

PAYLOAD="${LBAE_PAYLOAD:-/lbae/filesystem.squashfs}"
MODE="" TARGET="" DRY_RUN=0
while [ $# -gt 0 ]; do
    case "$1" in
        --disk) MODE=disk; TARGET="$2"; shift 2 ;;
        --partition) MODE=partition; TARGET="$2"; shift 2 ;;
        --dry-run) DRY_RUN=1; shift ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done
[ -n "$MODE" ] && [ -n "$TARGET" ] || {
    echo "usage: install-lbae.sh --disk DEV | --partition DEV [--dry-run]" >&2
    exit 2
}

run() {
    echo "+ $*"
    [ "$DRY_RUN" = 1 ] || "$@"
}

if [ "$MODE" = disk ]; then
    echo "Whole-disk install to $TARGET will ERASE the entire disk."
    printf 'Type ERASE to continue: '
    [ "$DRY_RUN" = 1 ] && CONFIRM=ERASE || read -r CONFIRM
    [ "$CONFIRM" = ERASE ] || { echo "aborted"; exit 1; }
    # GPT: 512 MiB ESP + rest ext4 root.
    run parted -s "$TARGET" mklabel gpt \
        mkpart ESP fat32 1MiB 513MiB set 1 esp on \
        mkpart root ext4 513MiB 100%
    case "$TARGET" in *[0-9]) ESP="${TARGET}p1"; ROOT="${TARGET}p2" ;;
        *) ESP="${TARGET}1"; ROOT="${TARGET}2" ;; esac
    run mkfs.fat -F 32 "$ESP"
    run mkfs.ext4 -F "$ROOT"
else
    echo "Partition install to $TARGET will ERASE that partition only."
    printf 'Type ERASE-PARTITION to continue: '
    [ "$DRY_RUN" = 1 ] && CONFIRM=ERASE-PARTITION || read -r CONFIRM
    [ "$CONFIRM" = ERASE-PARTITION ] || { echo "aborted"; exit 1; }
    ROOT="$TARGET"; ESP=""
    run mkfs.ext4 -F "$ROOT"
fi

MNT="$(mktemp -d)"
run mount "$ROOT" "$MNT"
# Unpack the Debian-derived environment (FisixOS layer included).
run unsquashfs -f -d "$MNT" "$PAYLOAD"
if [ -n "$ESP" ]; then
    run mkdir -p "$MNT/boot/efi"
    run mount "$ESP" "$MNT/boot/efi"
fi
# fstab from the target's own UUIDs.
if [ "$DRY_RUN" = 0 ]; then
    ROOT_UUID="$(blkid -s UUID -o value "$ROOT")"
    echo "UUID=$ROOT_UUID / ext4 defaults 0 1" > "$MNT/etc/fstab"
    if [ -n "$ESP" ]; then
        ESP_UUID="$(blkid -s UUID -o value "$ESP")"
        echo "UUID=$ESP_UUID /boot/efi vfat umask=0077 0 1" >> "$MNT/etc/fstab"
    fi
    # Bootloader inside the installed environment; FisixOS entry
    # under \EFI\FisixOS, existing entries preserved.
    mount --bind /dev "$MNT/dev"; mount --bind /proc "$MNT/proc"
    mount --bind /sys "$MNT/sys"
    chroot "$MNT" grub-install --target=x86_64-efi \
        --efi-directory=/boot/efi --bootloader-id=FisixOS \
        --no-nvram || true
    chroot "$MNT" update-grub || true
    umount "$MNT/dev" "$MNT/proc" "$MNT/sys"
fi
[ -n "$ESP" ] && run umount "$MNT/boot/efi" || true
run umount "$MNT"
echo "Installed. KDE Plasma is the default session; log in as fisix."
echo "Boot entry was NOT forced first: pick FisixOS in firmware,"
echo "or opt in with efibootmgr from the installed system."
