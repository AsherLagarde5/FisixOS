#!/usr/bin/env python3
"""Repack a .deb so FisixOS can install it.

Real Debian packages ship control.tar.xz / data.tar.xz (or .zst).
FisixOS's in-kernel .deb code supports gzip tars only (xz/zstd
decoders are a later step — see docs/DEB.md). This host tool
repacks: it reads the ar members, decompresses the xz/zst/bz2
tars with the host's libraries, recompresses them as gzip, and
writes a new .deb with the same control file and data files.

Usage: python3 tools/deb_repack_gz.py in.deb [out.deb]
  Default out: in-gz.deb next to the input.
The repacked .deb is byte-different from the original (different
compression) but installs the same files; verify with
`dpkg-deb -I out.deb` and `dpkg-deb -c out.deb`.
"""
import gzip
import io
import lzma
import os
import struct
import sys
import tarfile


def read_ar(data):
    if data[:8] != b"!<arch>\n":
        raise ValueError("not an ar archive")
    pos = 8
    members = []
    while pos + 60 <= len(data):
        hdr = data[pos:pos + 60]
        name = hdr[0:16].decode("ascii").strip()
        if name.endswith("/"):
            name = name[:-1]
        size = int(hdr[48:58].decode("ascii").strip() or "0")
        members.append((name, data[pos + 60:pos + 60 + size]))
        pos += 60 + size
        if pos % 2:
            pos += 1
    return members


def decompress_tar(blob, name):
    if name.endswith(".gz"):
        import gzip as gz
        return gz.decompress(blob)
    if name.endswith(".xz"):
        return lzma.decompress(blob)
    if name.endswith(".zst"):
        try:
            import zstandard
        except ImportError:
            raise SystemExit("zstd tar needs the 'zstandard' python module")
        return zstandard.ZstdDecompressor().decompress(blob)
    if name.endswith(".bz2"):
        import bz2
        return bz2.decompress(blob)
    return blob


def compress_gz(raw):
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", mtime=0) as gz:
        gz.write(raw)
    return buf.getvalue()


def ar_member(name, blob):
    hdr = "%-16s%-12d%-6d%-6d%-8o%-10d`\n" % (
        name + "/", 0, 0, 0, 0o100644, len(blob))
    out = hdr.encode("ascii") + blob
    if len(out) % 2:
        out += b"\n"
    return out


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    src = sys.argv[1]
    dst = sys.argv[2] if len(sys.argv) > 2 else src.replace(".deb", "-gz.deb")
    with open(src, "rb") as f:
        members = read_ar(f.read())
    out = [b"!<arch>\n"]
    for name, blob in members:
        if name.startswith("control.tar.") or name.startswith("data.tar."):
            raw = decompress_tar(blob, name)
            gz = compress_gz(raw)
            base = name.split(".tar")[0]  # "control.tar.xz" -> "control"
            out.append(ar_member(base + ".tar.gz", gz))
            print("repacked %s -> %s.tar.gz (%d -> %d bytes)"
                  % (name, base, len(blob), len(gz)))
        else:
            out.append(ar_member(name, blob))
    with open(dst, "wb") as f:
        f.write(b"".join(out))
    print("wrote %s" % dst)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
