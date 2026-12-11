# Attribution

## fx86 itself

fx86 is original code written for FisixOS, licensed under the
**GNU General Public License v2** (see `LICENSE`, the same licence
as FisixOS). No third-party code was copied into the translator
core.

## Prior art / inspiration (no code copied)

- **QEMU TCG** (GPLv2) — the dynamic binary translation concept:
  translate guest basic blocks to host code, keep them in a
  translation cache, fall back to an interpreter for uncovered
  instructions. fx86 follows the same architecture at a much
  smaller scale; no QEMU code is included.
- **Box64** (MIT) — x86_64-to-ARM64 translation, the same target
  pair as fx86; used as a reference for what coverage a real
  x86→ARM64 translator needs. No Box64 code is included.
- **Rosetta 2** (Apple, proprietary) — the user-facing concept:
  x86 code running transparently on Apple Silicon. No code, just
  the idea.

## Other components

- The UEFI application uses hand-written minimal EFI definitions
  (`uefi/uefi.h`) — the distro `gnu-efi` package is x86_64-only,
  so no gnu-efi code is used.
- The four test programs (`tests/test*.s`) are original, written
  for this project.
- LVGL and the rest of FisixOS are not involved in this module.
