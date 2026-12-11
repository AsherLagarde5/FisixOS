#!/usr/bin/env python3
"""ffs_tool.py - inspect and edit an FFS volume image without mounting (GPLv2).
Implements docs/FFS.md in pure Python (independent re-implementation, useful
as a cross-check of the C core).

Usage:
  ffs_tool.py <image> ls [path]
  ffs_tool.py <image> cat <path>
  ffs_tool.py <image> put <host-file> <ffs-path>
  ffs_tool.py <image> mkdir <ffs-path>
  ffs_tool.py <image> rm <ffs-path>
  ffs_tool.py <image> info
"""
import struct
import sys
import zlib

BS = 4096
MAGIC = b"FISIXFS1"


class FFSError(Exception):
    pass


def rd64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


def rd32(b, o):
    return struct.unpack_from("<I", b, o)[0]


class Vol:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.img = bytearray(f.read())
        self.path = path
        sb = self.img[:512]
        if sb[:8] != MAGIC:
            raise FFSError("not an FFS volume (bad magic)")
        if rd32(sb, 8) != 1:
            raise FFSError("unsupported FFS version")
        if rd32(sb, 12) != BS:
            raise FFSError("unsupported block size")
        crc_stored = rd32(sb, 144)
        tmp = bytearray(sb)
        tmp[144:148] = b"\0\0\0\0"
        if zlib.crc32(bytes(tmp)) & 0xFFFFFFFF != crc_stored:
            raise FFSError("superblock CRC32 mismatch")
        self.total = rd64(sb, 16)
        self.inode_count = rd64(sb, 24)
        self.itable = rd64(sb, 32)
        self.itable_blocks = rd64(sb, 40)
        self.bitmap = rd64(sb, 48)
        self.bitmap_blocks = rd64(sb, 56)
        self.data_start = rd64(sb, 64)
        self.free_blocks = rd64(sb, 80)
        self.label = sb[88:120].split(b"\0")[0].decode("utf-8", "replace")

    def save(self):
        with open(self.path, "wb") as f:
            f.write(self.img)

    def block(self, n):
        return self.img[n * BS:(n + 1) * BS]

    def inode(self, ino):
        off = self.itable * BS + ino * 128
        raw = self.img[off:off + 128]
        return {
            "type": raw[0],
            "size": rd32(raw, 4),
            "direct": [rd64(raw, 40 + i * 8) for i in range(8)],
            "indirect": rd64(raw, 104),
            "double": rd64(raw, 112),
            "raw": raw,
        }

    def file_blocks(self, ino):
        node = self.inode(ino)
        nblocks = (node["size"] + BS - 1) // BS
        out = []
        for i in range(nblocks):
            if i < 8:
                out.append(node["direct"][i])
            elif i < 520:
                ind = self.block(node["indirect"])
                out.append(rd64(ind, (i - 8) * 8))
            else:
                rem = i - 520
                dbl = self.block(node["double"])
                ind_no = rd64(dbl, (rem // 512) * 8)
                ind = self.block(ind_no)
                out.append(rd64(ind, (rem % 512) * 8))
        return out

    def dir_entries(self, ino):
        node = self.inode(ino)
        if node["type"] != 2:
            raise FFSError("not a directory")
        entries = []
        for i, b in enumerate(self.file_blocks(ino)):
            blk = self.block(b)
            for j in range(BS // 64):
                e = blk[j * 64:(j + 1) * 64]
                if rd64(e, 0) == 0:
                    continue
                entries.append((rd64(e, 0), e[8], e[16:16 + e[9]].decode("utf-8", "replace")))
        return entries

    def lookup(self, path):
        if path == "/":
            return 1
        cur = 1
        for comp in [c for c in path.split("/") if c]:
            found = None
            for ino, typ, name in self.dir_entries(cur):
                if name == comp:
                    found = ino
                    break
            if found is None:
                raise FFSError(f"not found: {path}")
            cur = found
        return cur

    def read_file(self, path):
        ino = self.lookup(path)
        node = self.inode(ino)
        if node["type"] != 1:
            raise FFSError("not a file")
        data = b"".join(bytes(self.block(b)) for b in self.file_blocks(ino))
        return data[:node["size"]]


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    vol = Vol(argv[1])
    cmd = argv[2]
    if cmd == "info":
        print(f"label: {vol.label}")
        print(f"total_blocks: {vol.total}  inode_count: {vol.inode_count}")
        print(f"inode_table: {vol.itable}+{vol.itable_blocks}  "
              f"bitmap: {vol.bitmap}+{vol.bitmap_blocks}  data_start: {vol.data_start}")
        print(f"free_blocks: {vol.free_blocks}")
    elif cmd == "ls":
        path = argv[3] if len(argv) > 3 else "/"
        for ino, typ, name in vol.dir_entries(vol.lookup(path)):
            if name in (".", ".."):
                continue
            print(name + ("/" if typ == 2 else ""))
    elif cmd == "cat":
        sys.stdout.buffer.write(vol.read_file(argv[3]))
    else:
        print(f"ffs_tool.py: {cmd} is read-only in this tool; "
              "use mkfs.ffs / the FUSE driver for writes", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
