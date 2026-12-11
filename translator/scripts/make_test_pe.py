#!/usr/bin/env python3
"""make_test_pe.py <flat.bin> <out.efi>
Wrap a flat x86_64 binary (assembled like the other fx86 tests) as a
single-section PE32+ UEFI application: one .text section holding the
whole flat binary, entry point at its start, no imports, no relocations
(the code must be fully RIP-relative / position-independent, like a
real UEFI app built with -fpic). ImageBase is 0x140000000, the usual
Windows x64 executable base, so the loader exercises relocation
handling only if the PE actually carries relocations (this one does
not -- see docs/WINDOWS.md Stage 1).
"""
import struct
import sys

inp, outp = sys.argv[1], sys.argv[2]
with open(inp, "rb") as f:
    code = f.read()

FILE_ALIGN = 0x200
SECT_ALIGN = 0x1000
IMAGE_BASE = 0x140000000


def align(v, a):
    return (v + a - 1) & ~(a - 1)


# Headers: DOS stub + PE sig + COFF + optional header + 1 section header.
opt_size = 240
headers_size = align(64 + 4 + 20 + opt_size + 40, FILE_ALIGN)
image_size = align(headers_size, SECT_ALIGN) + align(len(code), SECT_ALIGN)

dos = bytearray(64)
dos[0:2] = b"MZ"
struct.pack_into("<I", dos, 0x3C, 64)

coff = struct.pack("<HHIIIHH", 0x8664, 1, 0, 0, 0, opt_size, 0x2022)

opt = bytearray(opt_size)
struct.pack_into("<H", opt, 0, 0x20B)  # PE32+ magic
struct.pack_into("<I", opt, 16, SECT_ALIGN)  # AddressOfEntryPoint (.text RVA)
struct.pack_into("<Q", opt, 24, IMAGE_BASE)
struct.pack_into("<I", opt, 32, SECT_ALIGN)
struct.pack_into("<I", opt, 36, FILE_ALIGN)
struct.pack_into("<I", opt, 56, image_size)
struct.pack_into("<I", opt, 60, headers_size)
struct.pack_into("<H", opt, 68, 10)  # Subsystem: EFI application
struct.pack_into("<I", opt, 108, 16)  # NumberOfRvaAndSizes
# Data directories (16 x 8 bytes at offset 112): all zero (no reloc dir).

sec = struct.pack("<8sIIIIIIHHI", b".text\x00\x00\x00", len(code),
                  SECT_ALIGN, align(len(code), FILE_ALIGN),
                  headers_size, 0, 0, 0, 0, 0x60000020)

out = bytearray()
out += dos
out += b"PE\x00\x00"
out += coff
out += opt
out += sec
assert len(out) <= headers_size, f"headers {len(out)} > {headers_size}"
out += b"\x00" * (headers_size - len(out))
out += code
out += b"\x00" * (align(len(code), FILE_ALIGN) - len(code))

with open(outp, "wb") as f:
    f.write(out)
print(f"{outp}: {len(out)} bytes, .text {len(code)} bytes, "
      f"entry RVA 0x{SECT_ALIGN:x}, ImageBase 0x{IMAGE_BASE:x}")
