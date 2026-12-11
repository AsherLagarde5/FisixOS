#!/bin/sh
# Build a Rust .fse for FisixOS.
# Usage: ./build.sh hello|clipong [output.fse] [--arch x86_64|aarch64|riscv64]
#   ./build.sh hello
#   ./build.sh clipong ../../builtin-tools/compiled/clipong.fse
#   ./build.sh hello hello-aarch64.fse --arch aarch64
#   ./build.sh hello hello-riscv64.fse --arch riscv64
#
# What this does, and why it exists:
# - Rust stable cannot use a custom target JSON at all
#   ("custom targets are unstable and require -Zunstable-options").
# - The old target JSON was also out of date for rustc 1.100+:
#   `stack-protector` is now `supports-stack-protector` (fixed
#   in tools/*-unknown-fisix.json).
# - So this builds with nightly + rust-src, `-Zbuild-std=core`,
#   links with tools/fse*.ld (base 0x300000, entry fse_main),
#   then runs tools/make_fse.py to get the .fse.
# - The .fse API is the `fisix` crate in this folder (no_std,
#   no alloc): print / poll_key / sleep_ms / clear_screen etc.
#   from boot/fse.h API v3.
# - --arch picks the target: x86_64 (default), aarch64, riscv64.
#   Each arch has its own target JSON (tools/*-unknown-fisix.json)
#   and linker script (tools/fse[-aarch64|-riscv64].ld), and
#   make_fse.py stamps the arch into the .fse header so a runner
#   can refuse the wrong machine code instead of executing it.
set -e
APP="${1:-hello}"
OUT="${2:-$APP.fse}"
ARCH="x86_64"
for a in "$@"; do
  case "$a" in
    --arch) ;;
    --arch=*) ARCH="${a#--arch=}" ;;
  esac
done
# --arch value may also be the next arg after a bare --arch.
prev=""
for a in "$@"; do
  if [ "$prev" = "--arch" ]; then ARCH="$a"; fi
  prev="$a"
done
case "$ARCH" in
  x86_64)  TRIPLE="x86_64-unknown-fisix"; LDSCRIPT="fse.ld"; FSE_ARCH_ARGS="" ;;
  aarch64) TRIPLE="aarch64-unknown-fisix"; LDSCRIPT="fse-aarch64.ld"; FSE_ARCH_ARGS="--arch aarch64 --triple aarch64-linux-gnu-" ;;
  riscv64) TRIPLE="riscv64-unknown-fisix"; LDSCRIPT="fse-riscv64.ld"; FSE_ARCH_ARGS="--arch riscv64 --triple riscv64-linux-gnu-" ;;
  *) echo "build.sh: unknown --arch $ARCH (want x86_64|aarch64|riscv64)" >&2; exit 1 ;;
esac
# OUT may have been "--arch" if the user passed no output file.
case "$OUT" in --*) OUT="$APP.fse" ;; esac
DIR="$(cd "$(dirname "$0")" && pwd)"
OSC="$(dirname "$(dirname "$DIR")")"
TARGET="$OSC/tools/$TRIPLE.json"
PKG="fisix-$APP"
export PATH="$HOME/.cargo/bin:$PATH"
# Link freestanding: no CRT startup (no _start/main, entry is
# fse_main), no libc, and the .fse linker script (base 0x300000).
export RUSTFLAGS="-C link-arg=-nostdlib -C link-arg=-nostartfiles -C link-arg=-T$OSC/tools/$LDSCRIPT"
cd "$DIR"
cargo +nightly build --release -Zbuild-std=core -Zjson-target-spec \
  --target "$TARGET" -p "$PKG"
ELF="target/$TRIPLE/release/$PKG"
# cargo names the binary after the package, with -/_ as-is.
if [ ! -f "$ELF" ]; then
  echo "build.sh: expected ELF not found: $ELF" >&2
  ls "target/$TRIPLE/release/" >&2
  exit 1
fi
# shellcheck disable=SC2086
python3 "$OSC/tools/make_fse.py" $FSE_ARCH_ARGS "$ELF" "$OUT"
python3 "$OSC/tools/fse-maker.py" info "$OUT"
ls -l "$OUT"
