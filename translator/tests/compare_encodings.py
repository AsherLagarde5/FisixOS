#!/usr/bin/env python3
"""Compare emitter words (check_encodings.out) against aarch64 gas output
(ref_enc.dis from objdump). Usage: compare_encodings.py <out> <dis>"""
import re, sys

out_path, dis_path = sys.argv[1], sys.argv[2]

mine = []
with open(out_path) as f:
    for line in f:
        m = re.match(r"WORD ([0-9a-f]{8})", line.strip())
        if m:
            mine.append(m.group(1))

ref = []  # (word, mnemonic)
with open(dis_path) as f:
    for line in f:
        m = re.match(r"\s*[0-9a-f]+:\s+([0-9a-f]{8})\s+(.*)", line.strip())
        if m:
            ref.append((m.group(1), m.group(2).strip()))

print(f"emitter words: {len(mine)}, gas words: {len(ref)}")
bad = 0
for i, (w, mnem) in enumerate(ref):
    if i >= len(mine):
        print(f"[{i:2d}] MISSING emitter word, gas: {w}  {mnem}")
        bad += 1
        continue
    mark = "OK  " if mine[i] == w else "FAIL"
    if mine[i] != w:
        bad += 1
    print(f"[{i:2d}] {mark} emitter={mine[i]} gas={w}  {mnem}")
if len(mine) > len(ref):
    print(f"extra emitter words: {mine[len(ref):]}")
    bad += len(mine) - len(ref)
print("ENCODINGS " + ("PASS" if bad == 0 else f"FAIL ({bad} mismatches)"))
sys.exit(0 if bad == 0 else 1)
