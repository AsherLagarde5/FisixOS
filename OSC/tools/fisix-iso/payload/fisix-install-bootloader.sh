#!/bin/sh
# fisix-install-bootloader.sh - install the FisixOS multiboot bootloader
# into a freshly installed Debian or Ubuntu system.
#
# Runs inside the installer environment (Debian preseed late_command or
# Ubuntu autoinstall late-commands) with the target mounted, or later on
# the installed system itself. Idempotent: running it again refreshes the
# same files and does not duplicate UEFI boot entries.
#
# What it does:
#   1. Finds (or mounts) the EFI System Partition (ESP).
#   2. Installs \EFI\FisixOS\BOOTX64.EFI (the specialized FisixOS
#      multiboot bootloader; its microkernel and servers are compiled
#      into that one binary, there are no separate server files).
#   3. Copies the installed kernel + initrd onto the ESP as
#      \EFI\Debian\vmlinuz.efi + initrd.img (or \EFI\Ubuntu\...) so the
#      FisixOS bootloader can boot Linux directly via EFISTUB, ignoring
#      GRUB, and writes a Boot Loader Specification entry under
#      \loader\entries\ that the bootloader reads.
#   4. Installs /etc/kernel/postinst.d/zz-fisix-bootloader so kernel
#      upgrades refresh the ESP kernel/initrd/cmdline automatically.
#      (zz- prefix: it must run after initramfs-tools has generated the
#      new initrd.)
#   5. Creates a UEFI Boot#### entry "FisixOS" via efibootmgr when
#      available. BootOrder is changed only with --first-boot, and
#      existing entries are preserved.
#
# Secure Boot: the FisixOS bootloader is unsigned and will NOT load
# under Secure Boot (not even via shim). This script warns loudly if
# Secure Boot is on; disable Secure Boot or enroll a Machine Owner Key
# and sign BOOTX64.EFI yourself. See OSC/docs/WINDOWS-ISO-TOOL.md.
set -eu

TARGET="/"
ESP=""
PAYLOAD=""
DISTRO=""
FIRST_BOOT=0
REPLACE_GRUB=0
DRY_RUN=0
LOG_FILE=""

usage() {
    echo "usage: fisix-install-bootloader.sh [--target DIR] [--esp DIR]" >&2
    echo "       [--payload DIR] [--distro debian|ubuntu] [--first-boot]" >&2
    echo "       [--keep-grub|--replace-grub] [--dry-run]" >&2
}

while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --esp) ESP="$2"; shift 2 ;;
        --payload) PAYLOAD="$2"; shift 2 ;;
        --distro) DISTRO="$2"; shift 2 ;;
        --first-boot) FIRST_BOOT=1; shift ;;
        --keep-grub) REPLACE_GRUB=0; shift ;;
        --replace-grub) REPLACE_GRUB=1; shift ;;
        --dry-run) DRY_RUN=1; shift ;;
        *) echo "unknown argument: $1" >&2; usage; exit 2 ;;
    esac
done

# Normalize TARGET: "/" stays "/", "/target/" becomes "/target".
case "$TARGET" in
    /) ;;
    */) TARGET=$(printf '%s' "$TARGET" | sed 's:/*$::') ;;
esac
if [ "$TARGET" = "/" ]; then ROOT=""; else ROOT="$TARGET"; fi

if [ -z "$LOG_FILE" ]; then
    if [ "$DRY_RUN" = "1" ]; then
        LOG_FILE="$ROOT/var/log/fisix-bootloader.log"
    else
        LOG_FILE="$ROOT/var/log/fisix-bootloader.log"
    fi
fi
mkdir -p "$(dirname "$LOG_FILE")" 2>/dev/null || LOG_FILE="/tmp/fisix-bootloader.log"

log() {
    printf '%s\n' "$*"
    printf '%s\n' "$*" >> "$LOG_FILE" 2>/dev/null || true
}
die() { log "fisix-bootloader: ERROR: $*"; exit 1; }

# --- payload -------------------------------------------------------------
if [ -z "$PAYLOAD" ]; then
    SELF_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
    for cand in "$SELF_DIR" /cdrom/fisix /run/cdrom/fisix /media/cdrom/fisix; do
        if [ -f "$cand/BOOTX64.EFI" ]; then PAYLOAD="$cand"; break; fi
    done
fi
[ -n "$PAYLOAD" ] && [ -f "$PAYLOAD/BOOTX64.EFI" ] \
    || die "BOOTX64.EFI not found in payload (looked in ${PAYLOAD:-script dir and /cdrom/fisix})"

# --- distro --------------------------------------------------------------
if [ -z "$DISTRO" ] && [ -f "$ROOT/etc/os-release" ]; then
    DISTRO=$(sed -n 's/^ID=//p' "$ROOT/etc/os-release" | head -n 1 | tr -d '"')
fi
case "$DISTRO" in
    debian) ESP_VENDOR="Debian"; LABEL="Debian (direct)" ;;
    ubuntu) ESP_VENDOR="Ubuntu"; LABEL="Ubuntu (direct)" ;;
    *) die "unsupported distro '${DISTRO:-unknown}' (expected debian or ubuntu)" ;;
esac
log "fisix-bootloader: distro=$DISTRO target=$TARGET payload=$PAYLOAD first_boot=$FIRST_BOOT replace_grub=$REPLACE_GRUB dry_run=$DRY_RUN"

# --- Secure Boot warning ---------------------------------------------------
SB_STATE="unknown"
if command -v mokutil >/dev/null 2>&1; then
    SB_STATE=$(mokutil --sb-state 2>/dev/null || echo unknown)
fi
case "$SB_STATE" in
    *enabled*|*Enabled*)
        log "fisix-bootloader: WARNING: Secure Boot is ENABLED. The FisixOS"
        log "  bootloader is unsigned and will not load under Secure Boot."
        log "  Disable Secure Boot in firmware setup, or enroll a Machine"
        log "  Owner Key and sign \\EFI\\FisixOS\\BOOTX64.EFI with sbsign."
        log "  Continuing so the files are in place; GRUB remains usable."
        ;;
esac

# --- find the ESP ----------------------------------------------------------
ESP_MOUNTED_BY_US=""
find_esp() {
    if [ -n "$ESP" ]; then return 0; fi
    for cand in "$ROOT/boot/efi" /boot/efi "$ROOT/efi" /efi; do
        if [ -d "$cand/EFI" ] || [ "$DRY_RUN" = "1" ]; then
            if [ -d "$cand" ]; then ESP="$cand"; return 0; fi
        fi
    done
    # Look for a partition with the ESP type GUID and mount it.
    ESP_GUID="c12a7328-f81f-11d2-ba4b-00a0c93ec93b"
    if command -v lsblk >/dev/null 2>&1; then
        DEV=$(lsblk -rno PATH,PARTTYPE 2>/dev/null \
              | awk -v g="$ESP_GUID" 'tolower($2)==g {print $1; exit}')
        if [ -n "${DEV:-}" ]; then
            ESP=$(mktemp -d /tmp/fisix-esp.XXXXXX)
            if mount "$DEV" "$ESP" 2>/dev/null; then
                ESP_MOUNTED_BY_US="$ESP"
                log "fisix-bootloader: mounted ESP $DEV at $ESP"
                return 0
            fi
            rmdir "$ESP" 2>/dev/null || true
            ESP=""
        fi
    fi
    return 1
}
find_esp || die "could not find/mount the EFI System Partition (pass --esp DIR)"
[ -d "$ESP" ] || die "ESP directory $ESP does not exist"
log "fisix-bootloader: ESP at $ESP"

cleanup() {
    if [ -n "$ESP_MOUNTED_BY_US" ]; then
        umount "$ESP_MOUNTED_BY_US" 2>/dev/null || true
        rmdir "$ESP_MOUNTED_BY_US" 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

# --- kernel + initrd -------------------------------------------------------
KERNEL=""
INITRD=""
KVER=""
for k in "$ROOT"/boot/vmlinuz-*; do
    [ -f "$k" ] || continue
    ver=${k##*/vmlinuz-}
    if [ -f "$ROOT/boot/initrd.img-$ver" ]; then
        if [ -z "$KVER" ] || [ "$(printf '%s\n%s\n' "$KVER" "$ver" | sort -V | tail -n 1)" = "$ver" ]; then
            KVER="$ver"; KERNEL="$k"; INITRD="$ROOT/boot/initrd.img-$ver"
        fi
    fi
done
if [ -z "$KERNEL" ] && [ -f "$ROOT/boot/vmlinuz" ]; then
    KERNEL="$ROOT/boot/vmlinuz"; INITRD="$ROOT/boot/initrd.img"; KVER="current"
fi
[ -n "$KERNEL" ] && [ -f "$INITRD" ] \
    || die "no kernel+initrd pair found under $ROOT/boot (vmlinuz-*/initrd.img-*)"
log "fisix-bootloader: kernel $KERNEL ($KVER), initrd $INITRD"

# --- kernel command line ---------------------------------------------------
# Prefer the verbatim options from an existing grub.cfg (Ubuntu case,
# where GRUB was installed first); otherwise build root= from fstab.
CMDLINE=""
for cfg in "$ROOT/boot/grub/grub.cfg" "$ROOT/boot/grub2/grub.cfg"; do
    if [ -f "$cfg" ]; then
        CMDLINE=$(sed -n 's/^[[:space:]]*linux[[:space:]][^[:space:]]*[[:space:]]*//p' "$cfg" | head -n 1)
        [ -n "$CMDLINE" ] && break
    fi
done
if [ -z "$CMDLINE" ] && [ -f "$ROOT/etc/fstab" ]; then
    ROOT_SPEC=$(awk '$2=="/" {print $1; exit}' "$ROOT/etc/fstab")
    case "$ROOT_SPEC" in
        UUID=*) CMDLINE="root=$ROOT_SPEC ro" ;;
        /dev/*) CMDLINE="root=$ROOT_SPEC ro" ;;
        LABEL=*) CMDLINE="root=$ROOT_SPEC ro" ;;
    esac
fi
[ -n "$CMDLINE" ] || die "could not determine kernel command line (no grub.cfg linux line, no fstab root)"
log "fisix-bootloader: cmdline: $CMDLINE"

# --- install files (atomic-ish: write temp, then rename) -------------------
install_file() {  # src dst
    mkdir -p "$(dirname "$2")"
    cp "$1" "$2.fisix-tmp"
    mv "$2.fisix-tmp" "$2"
    log "fisix-bootloader: installed $2"
}

install_file "$PAYLOAD/BOOTX64.EFI" "$ESP/EFI/FisixOS/BOOTX64.EFI"
install_file "$KERNEL" "$ESP/EFI/$ESP_VENDOR/vmlinuz.efi"
install_file "$INITRD" "$ESP/EFI/$ESP_VENDOR/initrd.img"

# Boot Loader Specification entry: this is the loader-entry config the
# FisixOS bootloader reads for Linux-direct boot (see BOOTLOADER.md).
mkdir -p "$ESP/loader/entries"
BLS="$ESP/loader/entries/fisix-$DISTRO.conf"
cat > "$BLS.fisix-tmp" <<EOF
title $LABEL
version $KVER
linux /EFI/$ESP_VENDOR/vmlinuz.efi
initrd /EFI/$ESP_VENDOR/initrd.img
options $CMDLINE
EOF
mv "$BLS.fisix-tmp" "$BLS"
log "fisix-bootloader: wrote BLS entry $BLS"

# Manifest (informational; not BOOTNEXT.JSON, which is one-shot).
cat > "$ESP/EFI/FisixOS/BOOT.json.fisix-tmp" <<EOF
{"version":1,"distro":"$DISTRO","kernel":"\\\\EFI\\\\$ESP_VENDOR\\\\vmlinuz.efi","initrd":"\\\\EFI\\\\$ESP_VENDOR\\\\initrd.img","cmdline":"$CMDLINE","kernel_version":"$KVER"}
EOF
mv "$ESP/EFI/FisixOS/BOOT.json.fisix-tmp" "$ESP/EFI/FisixOS/BOOT.json"

# --- kernel upgrade hook ---------------------------------------------------
HOOK_DIR="$ROOT/etc/kernel/postinst.d"
mkdir -p "$HOOK_DIR"
HOOK="$HOOK_DIR/zz-fisix-bootloader"
cat > "$HOOK.fisix-tmp" <<EOF
#!/bin/sh
# Installed by fisix-install-bootloader.sh: refresh the ESP copy of the
# $DISTRO kernel/initrd after every kernel upgrade so the FisixOS
# bootloader direct-boots the current kernel, ignoring GRUB.
# zz- prefix: runs after initramfs-tools generates the new initrd.
set -eu
VERSION="\$1"
ESP="/boot/efi"
[ -d "\$ESP/EFI/FisixOS" ] || exit 0
KERNEL="/boot/vmlinuz-\$VERSION"
INITRD="/boot/initrd.img-\$VERSION"
[ -f "\$KERNEL" ] && [ -f "\$INITRD" ] || exit 0
mkdir -p "\$ESP/EFI/$ESP_VENDOR" "\$ESP/loader/entries"
cp "\$KERNEL" "\$ESP/EFI/$ESP_VENDOR/vmlinuz.efi.fisix-tmp"
mv "\$ESP/EFI/$ESP_VENDOR/vmlinuz.efi.fisix-tmp" "\$ESP/EFI/$ESP_VENDOR/vmlinuz.efi"
cp "\$INITRD" "\$ESP/EFI/$ESP_VENDOR/initrd.img.fisix-tmp"
mv "\$ESP/EFI/$ESP_VENDOR/initrd.img.fisix-tmp" "\$ESP/EFI/$ESP_VENDOR/initrd.img"
CMDLINE="$CMDLINE"
cat > "\$ESP/loader/entries/fisix-$DISTRO.conf.fisix-tmp" <<BLS
title $LABEL
version \$VERSION
linux /EFI/$ESP_VENDOR/vmlinuz.efi
initrd /EFI/$ESP_VENDOR/initrd.img
options \$CMDLINE
BLS
mv "\$ESP/loader/entries/fisix-$DISTRO.conf.fisix-tmp" "\$ESP/loader/entries/fisix-$DISTRO.conf"
echo "fisix-bootloader: ESP kernel refreshed to \$VERSION" >> /var/log/fisix-bootloader.log
EOF
chmod +x "$HOOK.fisix-tmp"
mv "$HOOK.fisix-tmp" "$HOOK"
log "fisix-bootloader: installed kernel hook $HOOK"

# --- UEFI boot entry -------------------------------------------------------
if [ "$DRY_RUN" = "1" ]; then
    log "fisix-bootloader: dry-run: skipping efibootmgr (first_boot=$FIRST_BOOT)"
elif command -v efibootmgr >/dev/null 2>&1 && [ -d /sys/firmware/efi ]; then
    EXISTING=$(efibootmgr 2>/dev/null | sed -n 's/^Boot\([0-9A-Fa-f]\{4\}\)\*\{0,1\}[[:space:]]*FisixOS.*/\1/p' | head -n 1)
    if [ -z "$EXISTING" ]; then
        ESP_SRC=$(findmnt -no SOURCE "$ESP" 2>/dev/null || true)
        DISK=""; PART=""
        if [ -n "$ESP_SRC" ] && command -v lsblk >/dev/null 2>&1; then
            PK=$(lsblk -rno PKNAME "$ESP_SRC" 2>/dev/null | head -n 1)
            PART=$(lsblk -rno PARTN "$ESP_SRC" 2>/dev/null | head -n 1)
            [ -n "$PK" ] && DISK="/dev/$PK"
        fi
        if [ -n "$DISK" ] && [ -n "$PART" ]; then
            efibootmgr --create --disk "$DISK" --part "$PART" \
                --loader '\EFI\FisixOS\BOOTX64.EFI' --label FisixOS >/dev/null
            EXISTING=$(efibootmgr 2>/dev/null | sed -n 's/^Boot\([0-9A-Fa-f]\{4\}\)\*\{0,1\}[[:space:]]*FisixOS.*/\1/p' | head -n 1)
            log "fisix-bootloader: created UEFI Boot$EXISTING FisixOS"
        else
            log "fisix-bootloader: WARNING: could not map ESP to disk/partition; no Boot#### entry created"
        fi
    else
        log "fisix-bootloader: UEFI Boot$EXISTING FisixOS already exists"
    fi
    if [ "$FIRST_BOOT" = "1" ] && [ -n "$EXISTING" ]; then
        ORDER=$(efibootmgr 2>/dev/null | sed -n 's/^BootOrder:[[:space:]]*//p' | head -n 1)
        NEW_ORDER="$EXISTING"
        OLD_IFS=$IFS; IFS=,
        for e in $ORDER; do
            [ "$e" = "$EXISTING" ] || NEW_ORDER="$NEW_ORDER,$e"
        done
        IFS=$OLD_IFS
        efibootmgr --bootorder "$NEW_ORDER" >/dev/null
        log "fisix-bootloader: BootOrder set to $NEW_ORDER (FisixOS first, existing entries preserved)"
    fi
else
    log "fisix-bootloader: efibootmgr or UEFI runtime unavailable; no Boot#### entry created (files are installed)"
fi

# --- optional GRUB displacement (Ubuntu; Debian skips GRUB in d-i) ---------
if [ "$REPLACE_GRUB" = "1" ]; then
    # Only after the FisixOS files above are verified in place.
    [ -f "$ESP/EFI/FisixOS/BOOTX64.EFI" ] && [ -f "$ESP/EFI/$ESP_VENDOR/vmlinuz.efi" ] \
        || die "refusing to remove GRUB: FisixOS boot files not verified"
    for f in shimx64.efi grubx64.efi mmx64.efi grub.cfg; do
        if [ -f "$ESP/EFI/$DISTRO/$f" ]; then
            rm -f "$ESP/EFI/$DISTRO/$f"
            log "fisix-bootloader: removed GRUB ESP file EFI/$DISTRO/$f (--replace-grub)"
        fi
    done
    if [ "$DRY_RUN" != "1" ] && command -v efibootmgr >/dev/null 2>&1 && [ -d /sys/firmware/efi ]; then
        for num in $(efibootmgr 2>/dev/null | sed -n 's/^Boot\([0-9A-Fa-f]\{4\}\)\*\{0,1\}[[:space:]]*ubuntu.*/\1/p'); do
            efibootmgr --bootnum "$num" --delete-bootnum >/dev/null 2>&1 || true
            log "fisix-bootloader: deleted UEFI Boot$num ubuntu (--replace-grub)"
        done
    fi
    log "fisix-bootloader: note: GRUB packages remain installed; only its ESP entry/files were removed"
else
    log "fisix-bootloader: GRUB kept as fallback entry (--keep-grub, the default)"
fi

log "fisix-bootloader: done. $LABEL via \\EFI\\FisixOS\\BOOTX64.EFI (unsigned: Secure Boot must be off or the binary MOK-signed)"
