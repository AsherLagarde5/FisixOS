#!/usr/bin/env python3
"""bin2h.py <input.bin> <output.h> <symbol>
Emit a C header with the binary as a byte array + length."""
import sys

inp, outp, sym = sys.argv[1], sys.argv[2], sys.argv[3]
with open(inp, "rb") as f:
    data = f.read()
with open(outp, "w") as f:
    f.write(f"/* generated from {inp}: do not edit */\n")
    f.write(f"static const unsigned char {sym}_bin[] = {{\n")
    for i in range(0, len(data), 12):
        f.write("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 12]) + ",\n")
    f.write("};\n")
    f.write(f"static const unsigned int {sym}_bin_len = {len(data)};\n")
print(f"{outp}: {len(data)} bytes -> {sym}_bin")
