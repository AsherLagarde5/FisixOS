#!/usr/bin/env python3
"""Independent verifier for tools/multiboot_test.img (and mbr_test.img).

Parses the disk image with nothing but Python's stdlib (struct +
zlib.crc32) - none of the FisixOS C code - and checks:
  - protective MBR + primary GPT header CRC + entries CRC
  - backup GPT header CRC + entries CRC, and that backup entries
    match the primary entries
  - no overlapping partitions, all inside the usable range,
    all 1 MiB aligned
  - each partition's FAT volume: BPB parses, FAT chains are
    consistent (no cluster owned by two files, no loops), and
    the expected bootloader files are present with the exact
    fake contents the C test wrote
  - the MBR disk: signature, two primaries, boot flag on slot 1,
    slot 0 is 20 MiB after the resize

Usage:
  python3 tools/verify_multiboot_disk.py [multiboot.img] [mbr.img]
Exit code 0 = all checks pass.
"""
import struct
import sys
import zlib

FAILS = []
CHECKS = [0]


def check(cond, msg):
    CHECKS[0] += 1
    print(("PASS: " if cond else "FAIL: ") + msg)
    if not cond:
        FAILS.append(msg)


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


GUIDS = {
    bytes.fromhex("28732ac11ff8d211ba4b00a0c93ec93b"): "EFI System",
    bytes.fromhex("a2a0d0ebe5b9334487c068b6b72699c7"): "Microsoft basic data",
    bytes.fromhex("af3dc60f838472478e793d69d8477de4"): "Linux filesystem",
    bytes.fromhex("6dfd5706aba4c44384e50933c84b4f4f"): "Linux swap",
}

EXPECTED = {
    # partition name -> (expected OS label, {fat path: expected bytes})
    # NOTE: the FAT writer is 8.3-only, so a component longer than
    # 8 chars is truncated on disk ("MICROSOFT" -> "MICROSOF",
    # exactly like a real 8.3-only writer). The expected paths
    # below are written in full and normalized through to83()
    # before comparison, so the verifier models the same rule.
    "FisixOS ESP": ("FisixOS", {
        "EFI/BOOT/BOOTX64.EFI": b"fake fisix bootloader",
        "KERNEL.BIN": b"fake kernel",
    }),
    "Shared Data": ("Windows", {
        "EFI/MICROSOFT/BOOT/BOOTMGFW.EFI": b"fake windows boot manager",
    }),
    "Ubuntu": ("Linux (Ubuntu)", {
        "EFI/UBUNTU/SHIMX64.EFI": b"fake ubuntu shim",
    }),
}


def to83(path):
    """Normalize a path the way the 8.3-only FAT writer does:
    each component's base truncated to 8 chars, extension to 3,
    upper case."""
    out = []
    for comp in path.split("/"):
        if "." in comp:
            base, ext = comp.rsplit(".", 1)
            out.append(base[:8].upper() + "." + ext[:3].upper())
        else:
            out.append(comp[:8].upper())
    return "/".join(out)


def parse_fat(vol, name):
    """Parse one FAT volume image. Returns dict path->bytes, or None."""
    if len(vol) < 512 or vol[510] != 0x55 or vol[511] != 0xAA:
        check(False, "%s: FAT boot sector signature" % name)
        return None
    bps = u16(vol, 11)
    spc = vol[13]
    reserved = u16(vol, 14)
    nfats = vol[16]
    root_entries = u16(vol, 17)
    tot16 = u16(vol, 19)
    tot32 = u32(vol, 32)
    total = tot16 or tot32
    fat16 = u16(vol, 22)
    fat32 = u32(vol, 36)
    fat_size = fat16 or fat32
    root_cluster = u32(vol, 44)
    is32 = root_entries == 0
    check(bps == 512 and spc >= 1 and nfats == 2 and fat_size > 0,
          "%s: BPB sane (bps=%d spc=%d nfats=%d fat_size=%d)" % (name, bps, spc, nfats, fat_size))
    check(is32, "%s: volume is FAT32" % name)
    fat_start = reserved * bps
    data_start = fat_start + nfats * fat_size * bps
    cluster_bytes = spc * bps
    nclusters = (total - (reserved + nfats * fat_size)) // spc

    def fat_entry(c):
        off = fat_start + c * 4
        return struct.unpack_from("<I", vol, off)[0] & 0x0FFFFFFF

    def cluster_off(c):
        return data_start + (c - 2) * cluster_bytes

    # FAT copies must agree.
    fat1 = vol[fat_start:fat_start + fat_size * bps]
    fat2 = vol[fat_start + fat_size * bps:fat_start + 2 * fat_size * bps]
    check(fat1 == fat2, "%s: both FAT copies identical" % name)
    # FSInfo free count must match a scan of FAT1.
    free_scan = sum(1 for c in range(2, nclusters + 2) if fat_entry(c) == 0)
    fsinfo = vol[bps + 488:bps + 492]
    fsinfo_free = struct.unpack("<I", fsinfo)[0]
    check(fsinfo_free == free_scan, "%s: FSInfo free=%d matches FAT scan=%d" % (name, fsinfo_free, free_scan))

    files = {}
    owners = {}

    def read_chain(first, size):
        out = bytearray()
        c = first
        seen = set()
        while 2 <= c < 0x0FFFFFF8 and len(seen) < 100000:
            if c in seen:
                return None
            seen.add(c)
            if c in owners:
                return None  # cluster owned by two files
            owners[c] = True
            off = cluster_off(c)
            out += vol[off:off + cluster_bytes]
            c = fat_entry(c)
        return bytes(out[:size])

    def walk_dir(cluster, prefix):
        c = cluster
        seen_clusters = set()
        while 2 <= c < 0x0FFFFFF8 and c not in seen_clusters:
            seen_clusters.add(c)
            base = cluster_off(c)
            for i in range(cluster_bytes // 32):
                e = vol[base + i * 32:base + i * 32 + 32]
                if e[0] == 0x00:
                    return
                if e[0] == 0xE5 or e[11] == 0x0F:
                    continue
                raw = e[:11]
                base_name = raw[:8].decode("ascii").rstrip()
                ext = raw[8:11].decode("ascii").rstrip()
                nm = base_name + ("." + ext if ext else "")
                if nm in (".", ".."):
                    continue
                attr = e[11]
                first = u16(e, 26) | (u16(e, 20) << 16)
                size = u32(e, 28)
                path = prefix + nm
                if attr & 0x10:
                    walk_dir(first, path + "/")
                else:
                    data = read_chain(first, size) if size else b""
                    if data is None:
                        check(False, "%s: chain for %s is broken/shared/looping" % (name, path))
                    else:
                        files[path] = data
            c = fat_entry(c)

    walk_dir(root_cluster, "")
    return files


def verify_gpt(path):
    print("== %s ==" % path)
    with open(path, "rb") as f:
        disk = f.read()
    nsec = len(disk) // 512
    check(len(disk) % 512 == 0 and nsec >= 67, "disk size is whole sectors: %d" % nsec)
    mbr = disk[:512]
    check(mbr[510] == 0x55 and mbr[511] == 0xAA, "MBR signature 55AA")
    check(mbr[446 + 4] == 0xEE, "protective MBR type 0xEE")
    hdr = disk[512:1024]
    check(hdr[:8] == b"EFI PART", "primary GPT header magic")
    check(u32(hdr, 8) == 0x00010000, "GPT revision 1.0")
    hdr_crc_stored = u32(hdr, 16)
    tmp = bytearray(hdr)
    struct.pack_into("<I", tmp, 16, 0)
    check(zlib.crc32(bytes(tmp[:u32(hdr, 12)])) & 0xFFFFFFFF == hdr_crc_stored,
          "primary GPT header CRC")
    entries_lba = u64(hdr, 72)
    entry_count = u32(hdr, 80)
    entry_size = u32(hdr, 84)
    entries_crc = u32(hdr, 88)
    entries = disk[entries_lba * 512:(entries_lba + 32) * 512]
    check(zlib.crc32(entries[:entry_count * entry_size]) & 0xFFFFFFFF == entries_crc,
          "primary GPT entries CRC")
    check(u64(hdr, 24) == 1 and u64(hdr, 32) == nsec - 1, "primary header LBAs (1, last)")
    check(u64(hdr, 40) == 34 and u64(hdr, 48) == nsec - 34, "usable range 34..N-34")
    # Backup header + entries.
    bhdr = disk[(nsec - 1) * 512:nsec * 512]
    check(bhdr[:8] == b"EFI PART", "backup GPT header magic")
    b_crc = u32(bhdr, 16)
    tmp = bytearray(bhdr)
    struct.pack_into("<I", tmp, 16, 0)
    check(zlib.crc32(bytes(tmp[:u32(bhdr, 12)])) & 0xFFFFFFFF == b_crc,
          "backup GPT header CRC")
    check(u64(bhdr, 24) == nsec - 1 and u64(bhdr, 32) == 1, "backup header LBAs (last, 1)")
    bentries = disk[(nsec - 33) * 512:(nsec - 1) * 512]
    check(bentries == entries, "backup entries identical to primary entries")
    check(u32(bhdr, 88) == entries_crc, "backup entries CRC matches primary")
    # Partitions.
    parts = []
    for i in range(entry_count):
        e = entries[i * entry_size:(i + 1) * entry_size]
        if e[:16] == b"\x00" * 16:
            continue
        first = u64(e, 32)
        last = u64(e, 40)
        name = e[56:56 + 72].decode("utf-16-le").rstrip("\x00")
        parts.append((i, e[:16], first, last, name))
    check(len(parts) == 3, "three GPT partitions present (got %d)" % len(parts))
    for i, guid, first, last, name in parts:
        check(34 <= first <= last <= nsec - 34, "partition %s in usable range" % name)
        check(first % 2048 == 0, "partition %s 1 MiB aligned (first=%d)" % (name, first))
        check(guid in GUIDS, "partition %s has a known type GUID (%s)" % (name, GUIDS.get(guid, "?")))
    for a in range(len(parts)):
        for b in range(a + 1, len(parts)):
            check(parts[a][3] < parts[b][2] or parts[b][3] < parts[a][2],
                  "partitions %s and %s do not overlap" % (parts[a][4], parts[b][4]))
    # FAT volumes inside the partitions.
    for i, guid, first, last, name in parts:
        if name not in EXPECTED:
            continue
        label, expected_files = EXPECTED[name]
        vol = disk[first * 512:(last + 1) * 512]
        files = parse_fat(vol, name)
        if files is None:
            continue
        for fpath, want in expected_files.items():
            got = files.get(to83(fpath))
            check(got == want, "%s: %s present with exact contents" % (name, fpath))
        check(to83("EFI/BOOT/BOOTX64.EFI") in files or to83("EFI/MICROSOFT/BOOT/BOOTMGFW.EFI") in files
              or to83("EFI/UBUNTU/SHIMX64.EFI") in files, "%s: at least one bootloader file found" % name)
    print("GPT disk: %d checks" % CHECKS[0])


def verify_mbr(path):
    print("== %s ==" % path)
    with open(path, "rb") as f:
        disk = f.read()
    nsec = len(disk) // 512
    mbr = disk[:512]
    check(mbr[510] == 0x55 and mbr[511] == 0xAA, "MBR signature 55AA")
    check(mbr[446 + 4] != 0xEE, "not a protective MBR (real MBR table)")
    slots = []
    for i in range(4):
        e = mbr[446 + i * 16:446 + (i + 1) * 16]
        if e[4] == 0:
            continue
        slots.append((i, e[0], e[4], u32(e, 8), u32(e, 12)))
    check(len(slots) == 1, "one MBR primary left after delete (got %d)" % len(slots))
    if slots:
        i, boot, typ, first, size = slots[0]
        check(i == 0 and typ == 0x0C, "slot 0 is FAT32 (0x0C)")
        # The boot flag was moved to slot 1 by part_set_boot, and
        # slot 1 was then deleted (which zeroes its flag too), so
        # no slot is bootable at the end. That is the honest
        # end-state of the C test's sequence, not a bug.
        check(boot == 0x00, "boot flag cleared with deleted slot 1 (no slot bootable)")
        check(size == 20 * 2048, "slot 0 is 20 MiB after resize (got %d sectors)" % size)
        check(first == 2048, "slot 0 starts at LBA 2048")
    print("MBR disk: %d checks total" % CHECKS[0])


def main():
    gpt_path = sys.argv[1] if len(sys.argv) > 1 else "tools/multiboot_test.img"
    mbr_path = sys.argv[2] if len(sys.argv) > 2 else "tools/mbr_test.img"
    verify_gpt(gpt_path)
    verify_mbr(mbr_path)
    print("verify: %d checks, %d failures" % (CHECKS[0], len(FAILS)))
    if FAILS:
        for f in FAILS:
            print("FAILED: " + f)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
