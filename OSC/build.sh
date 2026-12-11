#!/bin/sh
# Rebound OS / FisixOS build entry point.
#
#   ./build.sh [--mobile] [--arm | --riscv | --x86] [--pi]
#              [--terminal-only] [--legacy]
#              [--no-linux-support] [--no-dos-support]
#              [--no-internet-driver] [--no-github-check]
#              [--iso] [--death] [--run] [--ignore-errors] [--debug]
#              [--help]
#
# Rebound OS is the mobile edition of FisixOS (phones and
# tablets), built from this same repo -- it is not a separate
# project. --mobile just selects the mobile configuration.
# Target priority, Asher's order: ARM first, then RISC-V, then x86.
# See docs/REBOUND-OS.md for what each flag really does and
# which ones are stubs.
#
# Flags are parsed first and the architecture is resolved by
# priority (ARM > RISC-V > x86), not by argument order.
# Nothing in this script contacts GitHub or the network.

set -u
cd "$(dirname "$0")"

MOBILE=0 PI=0 ARM=0 RISCV=0 X86=0
TERMINAL_ONLY=0 LEGACY=0
NO_LINUX=0 NO_DOS=0 NO_NET=0 NO_GITHUB_CHECK=0
ISO=0 DEATH=0 RUN=0 IGNORE_ERRORS=0 DEBUG=0

usage() {
    sed -n '2,60p' "$0" | grep -E '^# ?' | sed 's/^# //;s/^#//'
    echo ""
    echo "Usage: ./build.sh [flags]"
    echo "  --mobile            Rebound OS mobile build (phone/tablet, touch-first)"
    echo "  --arm               Target ARM64 (default for --mobile)"
    echo "  --pi                Raspberry Pi target (ARM64; QEMU virt test path)"
    echo "  --riscv             Target RISC-V 64 (stub: no toolchain/port yet)"
    echo "  --x86               Target x86_64 (default without --mobile)"
    echo "  --terminal-only     No GUI shell, batch/serial terminal only"
    echo "  --legacy            Old-hardware mode (64 MB RAM, 512 MB disk, FPS warning)"
    echo "  --no-linux-support  Disable Linux ELF/.deb support (runtime refusal)"
    echo "  --no-dos-support    Drop Caramel DOS emulation from the build"
    echo "  --iso               Also build FisixOS.iso"
    echo "  --death             Include the 'make death' code (never executed here)"
    echo "  --run               Boot the result in QEMU after building"
    echo "  --no-internet-driver  Build without the e1000 network driver"
    echo "  --no-github-check   Skip any GitHub/network version check (build does none)"
    echo "  --ignore-errors     Keep going past non-fatal build errors (make -k)"
    echo "  --debug             Debug build (-O0 -g, FISIX_DEBUG)"
    echo "  --help              This help"
}

for arg in "$@"; do
    case "$arg" in
        --mobile)            MOBILE=1 ;;
        --arm)               ARM=1 ;;
        --pi)                PI=1; ARM=1 ;;
        --riscv)             RISCV=1 ;;
        --x86)               X86=1 ;;
        --terminal-only)     TERMINAL_ONLY=1 ;;
        --legacy)            LEGACY=1 ;;
        --no-linux-support)  NO_LINUX=1 ;;
        --no-dos-support)    NO_DOS=1 ;;
        --iso)               ISO=1 ;;
        --death)             DEATH=1 ;;
        --run)               RUN=1 ;;
        --no-internet-driver) NO_NET=1 ;;
        --no-github-check)   NO_GITHUB_CHECK=1 ;;
        --ignore-errors)     IGNORE_ERRORS=1 ;;
        --debug)             DEBUG=1 ;;
        --help|-h)           usage; exit 0 ;;
        *) echo "build.sh: unknown flag: $arg" >&2; usage >&2; exit 2 ;;
    esac
done

# --- Architecture resolution: ARM > RISC-V > x86 (Asher's order) ---
if [ "$ARM" = 1 ]; then ARCH=arm;
elif [ "$RISCV" = 1 ]; then ARCH=riscv;
elif [ "$X86" = 1 ]; then ARCH=x86;
elif [ "$MOBILE" = 1 ]; then ARCH=arm;   # mobile defaults to ARM
else ARCH=x86; fi

if [ "$PI" = 1 ] && [ "$ARCH" != "arm" ]; then
    echo "build.sh: --pi implies --arm; using ARM." >&2
    ARCH=arm
fi

# --- --no-github-check: the build performs no GitHub/network
# check at all (verified: no git ls-remote / curl in Makefile or
# build.sh). The flag is a guarantee, not a code path.
if [ "$NO_GITHUB_CHECK" = 1 ]; then
    echo "build.sh: GitHub check skipped (this build performs no network checks)."
fi

# --- --death: the 'make death' code is Asher's verbatim code in
# the Makefile ("You have been terminatered." + MWAHAHA loop).
# It is NEVER executed by a build: running it would loop forever
# writing files. This flag only confirms it is still present.
if [ "$DEATH" = 1 ]; then
    if grep -q '^death:' Makefile && grep -q 'You have been terminatered' Makefile; then
        echo "build.sh: death code present in Makefile (not executed -- it loops forever by design)."
    else
        echo "build.sh: ERROR: 'make death' code missing from Makefile." >&2
        exit 1
    fi
fi

# --- Failure handling ---
MAKE_OPTS=""
if [ "$IGNORE_ERRORS" = 1 ]; then MAKE_OPTS="-k"; fi
run_make() {
    # $1 = description; rest = make command. Fails fast unless
    # --ignore-errors was given.
    desc="$1"; shift
    echo "build.sh: $desc: $*"
    if [ "$IGNORE_ERRORS" = 1 ]; then
        "$@" || echo "build.sh: WARNING: '$desc' failed, continuing (--ignore-errors)." >&2
    else
        "$@" || { echo "build.sh: ERROR: '$desc' failed." >&2; exit 1; }
    fi
}

# --- Per-architecture defines / make variables ---
EXTRA=""
MAKE_VARS=""
if [ "$MOBILE" = 1 ]; then
    EXTRA="$EXTRA -DFISIX_MOBILE=1"
    MAKE_VARS="$MAKE_VARS ISO_LABEL=REBOUND"
fi
if [ "$TERMINAL_ONLY" = 1 ]; then EXTRA="$EXTRA -DFISIX_TERMINAL_ONLY=1"; fi
if [ "$LEGACY" = 1 ]; then EXTRA="$EXTRA -DFISIX_LEGACY=1"; fi
if [ "$NO_LINUX" = 1 ]; then
    EXTRA="$EXTRA -DFISIX_NO_LINUX_SUPPORT=1"
    MAKE_VARS="$MAKE_VARS FISIX_NO_LINUX_SUPPORT=1"
fi
if [ "$NO_DOS" = 1 ]; then MAKE_VARS="$MAKE_VARS FISIX_NO_DOS_SUPPORT=1"; fi
if [ "$NO_NET" = 1 ]; then
    EXTRA="$EXTRA -DFISIX_NO_INTERNET_DRIVER=1"
    MAKE_VARS="$MAKE_VARS FISIX_NO_INTERNET_DRIVER=1"
fi
if [ "$DEBUG" = 1 ]; then EXTRA="$EXTRA -O0 -g -DFISIX_DEBUG=1"; fi

echo "build.sh: Rebound OS / FisixOS build"
echo "build.sh:   mobile=$MOBILE arch=$ARCH pi=$PI terminal-only=$TERMINAL_ONLY legacy=$LEGACY"
echo "build.sh:   no-linux=$NO_LINUX no-dos=$NO_DOS no-net=$NO_NET iso=$ISO run=$RUN debug=$DEBUG"

# --- Flag stamp: make does NOT track flag changes, so a build
# with different flags must start clean, or make will happily
# reuse objects built with the old flags (this bit us once:
# a -O0 -g EFI loader was reused by a later normal build and
# OVMF refused to load it). ---
STAMP="arch=$ARCH mobile=$MOBILE pi=$PI extra=$EXTRA vars=$MAKE_VARS"
if [ -f .build-flags ] && [ "$(cat .build-flags)" != "$STAMP" ]; then
    echo "build.sh: flags changed since last build -- cleaning first."
    if [ "$ARCH" = "arm" ]; then make -C arm64 clean >/dev/null 2>&1 || true;
    else make clean >/dev/null 2>&1 || true; fi
fi
printf '%s' "$STAMP" > .build-flags

# --- RISC-V: stub. No port and no toolchain on this machine. ---
if [ "$ARCH" = "riscv" ]; then
    echo "build.sh: ERROR: RISC-V target is a stub." >&2
    echo "build.sh:   No RISC-V port exists in this repo (no riscv/ directory)," >&2
    echo "build.sh:   and no riscv64-linux-gnu-gcc toolchain is installed." >&2
    echo "build.sh:   Install a RISC-V cross toolchain and port the kernel first." >&2
    exit 1
fi

# --- ARM64: the existing arm64/ port (QEMU virt, serial shell). ---
if [ "$ARCH" = "arm" ]; then
    if ! command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
        echo "build.sh: ERROR: aarch64-linux-gnu-gcc not found." >&2
        echo "build.sh:   Install it, e.g.: sudo apt-get install gcc-aarch64-linux-gnu" >&2
        echo "build.sh:   (on this VM the .debs are in /var/cache/apt/archives/)" >&2
        exit 1
    fi
    if [ "$PI" = 1 ]; then
        echo "build.sh: NOTE: --pi builds the ARM64 kernel; there is no Pi-specific"
        echo "build.sh:   (BCM2712 UART/GPIO/display) kernel yet, so the test path is"
        echo "build.sh:   QEMU virt, not a real Raspberry Pi. See docs/REBOUND-OS.md."
    fi
    if [ "$MOBILE" = 1 ]; then
        echo "build.sh: NOTE: Rebound OS on ARM64 is the arm64 bring-up kernel"
        echo "build.sh:   (serial shell, no LVGL GUI yet -- the GUI is x86-only for now)."
    fi
    run_make "ARM64 kernel" make -C arm64 $MAKE_OPTS
    ls -l arm64/kernel_arm.bin
    if [ "$RUN" = 1 ]; then
        run_make "ARM64 QEMU boot test" make -C arm64 test
    fi
    echo "build.sh: done. ARM64 kernel: arm64/kernel_arm.bin"
    exit 0
fi

# --- x86_64: the main FisixOS kernel + EFI loader. ---
# shellcheck disable=SC2086
run_make "x86_64 kernel" make $MAKE_OPTS $MAKE_VARS EXTRA_CFLAGS="$EXTRA" kernel
# shellcheck disable=SC2086
run_make "x86_64 EFI loader" make $MAKE_OPTS $MAKE_VARS EXTRA_CFLAGS="$EXTRA" all
ls -l kernel.bin EFI/BOOT/BOOTX64.EFI

if [ "$ISO" = 1 ]; then
    # shellcheck disable=SC2086
    run_make "ISO" make $MAKE_OPTS $MAKE_VARS EXTRA_CFLAGS="$EXTRA" iso
    ls -l FisixOS.iso
fi

if [ "$RUN" = 1 ]; then
    echo "build.sh: booting x86_64 ISO in QEMU (headless, 60s, serial log check)..."
    if [ ! -f FisixOS.iso ]; then
        # shellcheck disable=SC2086
        run_make "ISO (needed for --run)" make $MAKE_OPTS $MAKE_VARS EXTRA_CFLAGS="$EXTRA" iso
    fi
    make fresh-vars >/dev/null 2>&1 || true
    OVMF_CODE=$(ls /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd /usr/share/edk2/x64/OVMF_CODE.4m.fd 2>/dev/null | head -1)
    rm -f /tmp/rebound-run-serial.log
    timeout 60 qemu-system-x86_64 -m 512 \
        -drive "if=pflash,format=raw,readonly=on,file=$OVMF_CODE" \
        -drive if=pflash,format=raw,file=OVMF_VARS.fd \
        -cdrom FisixOS.iso -hdb qemu-test-disk.img -boot d -net none \
        -display none -serial file:/tmp/rebound-run-serial.log >/dev/null 2>&1 || true
    if grep -q "EFI_MAIN_START" /tmp/rebound-run-serial.log 2>/dev/null; then
        echo "build.sh: --run: QEMU booted to EFI loader (EFI_MAIN_START seen)."
        grep -E "BOOT_MENU|MINREQ_OK|FIRST_SETUP_START" /tmp/rebound-run-serial.log | head -5 || true
    else
        echo "build.sh: --run: WARNING: EFI_MAIN_START not seen in serial log within 60s." >&2
        tail -5 /tmp/rebound-run-serial.log 2>/dev/null || true
        [ "$IGNORE_ERRORS" = 1 ] || exit 1
    fi
fi

echo "build.sh: done. x86_64 kernel: kernel.bin"
