#!/usr/bin/env python3
"""Independent verifier for tools/rwfs_test.img.

Parses the FAT32 image with nothing but Python's stdlib - none
of the FisixOS C code - and checks:
  - BPB sane, FAT32, both FAT copies identical
  - FSInfo free-cluster count matches a scan of FAT1
  - no cluster owned by two files, no chain loops
  - expected files present with exact contents:
      HELLO.TXT == "short\\n" (overwritten twice, truncated)
      KEEP.TXT  == "do not touch this file\\n"
      DATA/INNER.TXT == "inside the subdirectory\\n"
      EMPTY.TXT exists, size 0
      BIG.BIN is gone (deleted)
      USR/SHARE/DOC/FISIXAPP/README.TXT exists (persisted .deb file)
      VFS.TXT is gone (deleted via vfs), VFSDIR exists

Usage: python3 tools/verify_rwfs_img.py [rwfs_test.img]
Exit code 0 = all checks pass.
"""
import struct
import sys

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


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "tools/rwfs_test.img"
    with open(path, "rb") as f:
        vol = f.read()
    check(len(vol) == 128 * 1024 * 1024, "image is 128 MiB")
    check(vol[510] == 0x55 and vol[511] == 0xAA, "boot sector signature 55AA")
    bps = u16(vol, 11)
    spc = vol[13]
    reserved = u16(vol, 14)
    nfats = vol[16]
    root_entries = u16(vol, 17)
    tot32 = u32(vol, 32)
    fat_size = u32(vol, 36)
    root_cluster = u32(vol, 44)
    check(bps == 512 and spc == 2 and reserved == 32 and nfats == 2,
          "BPB: bps=512 spc=2 reserved=32 nfats=2")
    check(root_entries == 0 and tot32 * 512 == len(vol), "FAT32, total sectors match image size")
    check(vol[82:90] == b"FAT32   ", "filesystem type string FAT32")
    fat_start = reserved * bps
    data_start = fat_start + nfats * fat_size * bps
    cluster_bytes = spc * bps
    nclusters = (tot32 - (reserved + nfats * fat_size)) // spc
    check(nclusters >= 65525, "cluster count %d is a valid FAT32 size" % nclusters)
    fat1 = vol[fat_start:fat_start + fat_size * bps]
    fat2 = vol[fat_start + fat_size * bps:fat_start + 2 * fat_size * bps]
    check(fat1 == fat2, "both FAT copies identical")

    def fat_entry(c):
        return struct.unpack_from("<I", vol, fat_start + c * 4)[0] & 0x0FFFFFFF

    def cluster_off(c):
        return data_start + (c - 2) * cluster_bytes

    free_scan = sum(1 for c in range(2, nclusters + 2) if fat_entry(c) == 0)
    fsinfo_free = u32(vol, 512 + 488)
    check(fsinfo_free == free_scan, "FSInfo free=%d matches FAT scan=%d" % (fsinfo_free, free_scan))
    check(u32(vol, 512) == 0x41615252 and u32(vol, 512 + 484) == 0x61417272,
          "FSInfo signatures present")

    files = {}
    owners = {}

    def read_chain(first, size):
        out = bytearray()
        c = first
        seen = set()
        while 2 <= c < 0x0FFFFFF8:
            if c in seen or c in owners:
                return None
            seen.add(c)
            owners[c] = True
            out += vol[cluster_off(c):cluster_off(c) + cluster_bytes]
            c = fat_entry(c)
        return bytes(out[:size])

    def walk_dir(cluster, prefix):
        c = cluster
        seen = set()
        while 2 <= c < 0x0FFFFFF8 and c not in seen:
            seen.add(c)
            base = cluster_off(c)
            for i in range(cluster_bytes // 32):
                e = vol[base + i * 32:base + i * 32 + 32]
                if e[0] == 0x00:
                    return
                if e[0] == 0xE5 or e[11] == 0x0F:
                    continue
                nm = e[:8].decode("ascii").rstrip()
                ext = e[8:11].decode("ascii").rstrip()
                name = nm + ("." + ext if ext else "")
                if name in (".", ".."):
                    continue
                first = u16(e, 26) | (u16(e, 20) << 16)
                size = u32(e, 28)
                path = prefix + name
                if e[11] & 0x10:
                    walk_dir(first, path + "/")
                else:
                    data = read_chain(first, size) if size else b""
                    if data is None:
                        check(False, "chain for %s is broken/shared/looping" % path)
                    else:
                        files[path] = data
            c = fat_entry(c)

    walk_dir(root_cluster, "")
    check(files.get("HELLO.TXT") == b"short\n", "HELLO.TXT == 'short' (truncated overwrite)")
    check(files.get("KEEP.TXT") == b"do not touch this file\n", "KEEP.TXT intact")
    check(files.get("DATA/INNER.TXT") == b"inside the subdirectory\n", "DATA/INNER.TXT intact")
    check(files.get("EMPTY.TXT") == b"", "EMPTY.TXT exists, zero length")
    check("BIG.BIN" not in files, "BIG.BIN gone (deleted)")
    check("VFS.TXT" not in files, "VFS.TXT gone (deleted via vfs)")
    check(files.get("USR/SHARE/DOC/FISIXAPP/README.TXT") is not None
          and len(files["USR/SHARE/DOC/FISIXAPP/README.TXT"]) > 0,
          "persisted .deb README.txt present on disk")
    # Directories are not in `files`; re-walk to confirm VFSDIR + USR exist.
    dirs = set()

    def walk_dirs(cluster, prefix):
        c = cluster
        seen = set()
        while 2 <= c < 0x0FFFFFF8 and c not in seen:
            seen.add(c)
            base = cluster_off(c)
            for i in range(cluster_bytes // 32):
                e = vol[base + i * 32:base + i * 32 + 32]
                if e[0] == 0x00:
                    return
                if e[0] == 0xE5 or e[11] == 0x0F:
                    continue
                nm = e[:8].decode("ascii").rstrip()
                if nm in (".", ".."):
                    continue
                if e[11] & 0x10:
                    first = u16(e, 26) | (u16(e, 20) << 16)
                    dirs.add(prefix + nm)
                    walk_dirs(first, prefix + nm + "/")
            c = fat_entry(c)

    walk_dirs(root_cluster, "")
    check("DATA" in dirs and "VFSDIR" in dirs and "USR" in dirs,
          "directories DATA, VFSDIR, USR exist")
    check("USR/SHARE" in dirs and "USR/SHARE/DOC" in dirs and "USR/SHARE/DOC/FISIXAPP" in dirs,
          "nested .deb directories USR/SHARE/DOC/FISIXAPP exist")

    print("verify_rwfs: %d checks, %d failures" % (CHECKS[0], len(FAILS)))
    if FAILS:
        for f in FAILS:
            print("FAILED: " + f)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
