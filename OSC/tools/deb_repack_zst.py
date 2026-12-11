#!/usr/bin/env python3
"""Repack a .deb with zstd-compressed tars.

Used to build a real zstd .deb for the FisixOS host test
(tools/deb_host_test.c): it takes a .deb (usually the xz hello),
decompresses its tars with the host's libraries, recompresses them
as zstd at dpkg's default level 3, and writes a new .deb with the
same control file and data files. Level 3 is what dpkg-deb uses
unless the builder overrides it (DPKG_ZSTD_CLEVEL_DEFAULT), so
this is what a real Debian .zst .deb looks like.

Usage: python3 tools/deb_repack_zst.py in.deb [out.deb]
  Default out: in-zst.deb next to the input.
Requires the `zstd` command-line tool (preferred) or the
`zstandard` python module as a fallback.
The repacked .deb is byte-different from the original (different
compression) but installs the same files; verify with
`dpkg-deb -I out.deb` and `dpkg-deb -c out.deb`.
"""
import io
import lzma
import os
import shutil
import subprocess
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
            raise SystemExit("zstd tar needs the 'zstandard' python module or zstd CLI")
        return zstandard.ZstdDecompressor().decompress(blob)
    if name.endswith(".bz2"):
        import bz2
        return bz2.decompress(blob)
    return blob


def compress_zst(raw, level=3):
    """Compress at dpkg's default zstd level 3. Prefer the zstd CLI
    (it stores the content size in the frame header, like dpkg
    does); fall back to the zstandard module."""
    zstd = shutil.which("zstd")
    if zstd:
        p = subprocess.run(
            [zstd, "-q", "-f", "-%d" % level, "-c"],
            input=raw, capture_output=True)
        if p.returncode != 0:
            raise SystemExit("zstd failed: %s" % p.stderr.decode("utf-8", "replace"))
        return p.stdout
    try:
        import zstandard
    except ImportError:
        raise SystemExit("no zstd CLI and no 'zstandard' python module")
    cctx = zstandard.ZstdCompressor(level=level, write_content_size=True)
    return cctx.compress(raw)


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
    dst = sys.argv[2] if len(sys.argv) > 2 else src.replace(".deb", "-zst.deb")
    with open(src, "rb") as f:
        members = read_ar(f.read())
    out = [b"!<arch>\n"]
    for name, blob in members:
        if name.startswith("control.tar.") or name.startswith("data.tar."):
            raw = decompress_tar(blob, name)
            zst = compress_zst(raw)
            base = name.split(".tar")[0]  # "control.tar.xz" -> "control"
            out.append(ar_member(base + ".tar.zst", zst))
            print("repacked %s -> %s.tar.zst (%d -> %d bytes)"
                  % (name, base, len(blob), len(zst)))
        else:
            out.append(ar_member(name, blob))
    with open(dst, "wb") as f:
        f.write(b"".join(out))
    print("wrote %s" % dst)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
