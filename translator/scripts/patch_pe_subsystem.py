#!/usr/bin/env python3
"""patch_pe.py <pe-file> <subsystem> [imagebase]
Fix up a PE32+ image produced by objcopy (which zeroes several
fields the UEFI loader validates):
  - Subsystem (EFI application = 10)
  - ImageBase (objcopy writes 0; RVAs are relative to 0x100000000)
  - SectionAlignment = 0x1000, FileAlignment = 0x200
  - SizeOfImage / SizeOfHeaders (computed from the section table)
Usage: patch_pe.py BOOTAA64.EFI 10 0x100000000"""
import struct, sys

path, subsystem = sys.argv[1], int(sys.argv[2])
imagebase = int(sys.argv[3], 0) if len(sys.argv) > 3 else None

def align_up(v, a):
    return (v + a - 1) & ~(a - 1)

with open(path, "r+b") as f:
    data = bytearray(f.read())
    if data[:2] != b"MZ":
        sys.exit("not an MZ/PE file")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\0\0":
        sys.exit("no PE signature")
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x20B:
        sys.exit(f"not PE32+ (magic 0x{magic:x})")
    nsec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    sec_off = pe_off + 24 + opt_size
    # Subsystem at opt+68.
    old_sub = struct.unpack_from("<H", data, opt_off + 68)[0]
    struct.pack_into("<H", data, opt_off + 68, subsystem)
    # ImageBase at opt+24.
    if imagebase is not None:
        old_ib = struct.unpack_from("<Q", data, opt_off + 24)[0]
        struct.pack_into("<Q", data, opt_off + 24, imagebase)
    else:
        old_ib = struct.unpack_from("<Q", data, opt_off + 24)[0]
        imagebase = old_ib
    # SectionAlignment (opt+32) / FileAlignment (opt+36).
    struct.pack_into("<I", data, opt_off + 32, 0x1000)
    struct.pack_into("<I", data, opt_off + 36, 0x200)
    # SizeOfImage (opt+56): max section end, aligned to SectionAlignment.
    end = 0
    first_raw = None
    for i in range(nsec):
        s = sec_off + i * 40
        vaddr = struct.unpack_from("<I", data, s + 12)[0]
        vsize = struct.unpack_from("<I", data, s + 8)[0]
        rawptr = struct.unpack_from("<I", data, s + 20)[0]
        if rawptr and (first_raw is None or rawptr < first_raw):
            first_raw = rawptr
        end = max(end, vaddr + vsize)
    size_image = align_up(end, 0x1000)
    struct.pack_into("<I", data, opt_off + 56, size_image)
    # SizeOfHeaders (opt+60): headers end aligned to FileAlignment.
    size_headers = align_up(first_raw or 0x200, 0x200)
    struct.pack_into("<I", data, opt_off + 60, size_headers)
    f.seek(0)
    f.write(data)
print(f"{path}: subsystem {old_sub} -> {subsystem}, "
      f"imagebase 0x{old_ib:x} -> 0x{imagebase:x}, "
      f"SectionAlignment 0x1000, FileAlignment 0x200, "
      f"SizeOfImage 0x{size_image:x}, SizeOfHeaders 0x{size_headers:x}")
