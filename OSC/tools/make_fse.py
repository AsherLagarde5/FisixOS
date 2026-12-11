#!/usr/bin/env python3
"""Build a .fse (FiSix Executable) from an ELF file.

Usage:
  python3 make_fse.py [--arch x86_64|aarch64|riscv64]
                      [--triple PREFIX] input.elf output.fse

The ELF must be linked with tools/fse.ld (base 0x300000, entry
fse_main) or the arch equivalent (fse-aarch64.ld / fse-riscv64.ld).
This tool extracts the flat binary with objcopy, finds fse_main
with nm, and writes the 64-byte FSE1 header (see boot/fse.h)
followed by the binary.

--arch writes the architecture into header reserved[0]
(FSE_ARCH_*: x86_64=0, aarch64=1, riscv64=2). Default is x86_64,
which is also what every .fse built before this field existed
carries (reserved[0] == 0), so old files stay valid.
--triple prefixes objcopy/nm, e.g. --triple aarch64-linux-gnu-.

Entry offset in the file = 64 + (fse_main_addr - 0x300040).
The loader loads the binary at 0x300000, so the entry address
becomes 0x300000 + (entry_offset - 64) = fse_main_addr. Correct.
"""
import argparse, struct, subprocess, sys, os

LOAD = 0x300000
LINK_BASE = 0x300000
HEADER_SIZE = 64

ARCHES = {"x86_64": 0, "aarch64": 1, "riscv64": 2}

def main():
    ap = argparse.ArgumentParser(description="Build a .fse from an ELF file")
    ap.add_argument("--arch", choices=sorted(ARCHES), default="x86_64",
                    help="target architecture (default x86_64)")
    ap.add_argument("--triple", default="",
                    help="prefix for objcopy/nm, e.g. aarch64-linux-gnu-")
    ap.add_argument("elf")
    ap.add_argument("out")
    args = ap.parse_args()

    objcopy = args.triple + "objcopy"
    nm_tool = args.triple + "nm"
    # flat binary
    tmp = args.out + ".bin"
    subprocess.check_call([objcopy, "-O", "binary", args.elf, tmp])
    # symbol
    nm = subprocess.check_output([nm_tool, args.elf], text=True)
    entry = None
    for line in nm.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2] == "fse_main":
            entry = int(parts[0], 16)
            break
    if entry is None:
        print("make_fse: no fse_main symbol in ELF", file=sys.stderr)
        return 1
    with open(tmp, "rb") as f:
        code = f.read()
    os.remove(tmp)
    entry_offset = HEADER_SIZE + (entry - LINK_BASE)
    if entry_offset < HEADER_SIZE or entry_offset >= HEADER_SIZE + len(code):
        print(f"make_fse: entry {entry:#x} out of range, link with tools/fse.ld", file=sys.stderr)
        return 1
    hdr = struct.pack("<IIIIII", 0x31455346, 1, entry_offset, len(code), 3,
                      ARCHES[args.arch])
    hdr += b"\x00" * (HEADER_SIZE - len(hdr))
    with open(args.out, "wb") as f:
        f.write(hdr)
        f.write(code)
    print(f"fse: {args.out} arch={args.arch} entry={entry:#x} code={len(code)} bytes")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
