#!/usr/bin/env python3
"""Build the test .deb used by tools/deb_host_test.c.

Creates test-fisixapp.deb (gzip tars, so the in-kernel code can
read it) containing:
  control: Package: fisixapp, Version: 1.0, Architecture: amd64,
           Depends: libc6 (>= 2.38), Description: FisixOS test package
  data:
    ./usr/share/doc/fisixapp/README.txt  - plain text file
    ./usr/bin/fisixapp.fse               - a real .fse built from
      OSC/apps/hello.c with tools/make_fse.py (runs via proc_run_fse)
    ./usr/bin/static-hello               - a static Linux x86-64 ELF
      built on the host (gcc -static), for the static-ELF load test
    ./usr/bin/hello                      - placeholder text (the real
      dynamic Debian hello is tested separately, see deb_host_test.c)

Usage: python3 tools/make_test_deb.py [out.deb]
  Default out: OSC/tools/test-fisixapp.deb
Requires: host gcc, ar, tar, gzip, python3, and the FisixOS
tools/make_fse.py + tools/fse.ld in the tree.
"""
import gzip
import io
import os
import subprocess
import sys
import tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
OSC = os.path.dirname(HERE)


def gz_tar(entries):
    """entries: list of (path, bytes, mode). Returns gzip'd tar bytes."""
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w") as tf:
        for path, data, mode in entries:
            ti = tarfile.TarInfo(path)
            ti.size = len(data)
            ti.mode = mode
            ti.mtime = 0
            tf.addfile(ti, io.BytesIO(data))
    raw = buf.getvalue()
    out = io.BytesIO()
    with gzip.GzipFile(fileobj=out, mode="wb", mtime=0) as gz:
        gz.write(raw)
    return out.getvalue()


def ar_member(name, blob):
    hdr = "%-16s%-12d%-6d%-6d%-8o%-10d`\n" % (
        name + "/", 0, 0, 0, 0o100644, len(blob))
    out = hdr.encode("ascii") + blob
    if len(out) % 2:
        out += b"\n"
    return out


def build_fse(tmp):
    """Build a real .fse from apps/hello.c, return its bytes."""
    src = os.path.join(OSC, "apps", "hello.c")
    elf = os.path.join(tmp, "hello.elf")
    fse = os.path.join(tmp, "hello.fse")
    subprocess.check_call([
        "x86_64-linux-gnu-gcc", "-ffreestanding", "-nostdlib",
        "-fno-stack-protector", "-Wl,-T," + os.path.join(HERE, "fse.ld"),
        "-o", elf, src])
    subprocess.check_call([
        sys.executable, os.path.join(HERE, "make_fse.py"), elf, fse])
    with open(fse, "rb") as f:
        return f.read()


def build_static_elf(tmp):
    """Build a static Linux x86-64 ELF that prints via write+exit."""
    src = os.path.join(tmp, "static_hello.c")
    with open(src, "w") as f:
        f.write('#include <unistd.h>\n'
                'int main(void) { const char *m = "STATIC HELLO\\n"; '
                'write(1, m, 13); return 0; }\n')
    elf = os.path.join(tmp, "static-hello")
    subprocess.check_call([
        "gcc", "-static", "-O2", "-o", elf, src])
    with open(elf, "rb") as f:
        return f.read()


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "test-fisixapp.deb")
    import tempfile
    tmp = tempfile.mkdtemp(prefix="fisix-deb-")
    try:
        fse = build_fse(tmp)
        static_elf = build_static_elf(tmp)
    except subprocess.CalledProcessError as e:
        print("make_test_deb: build failed: %s" % e)
        return 1
    control = (b"Package: fisixapp\nVersion: 1.0\nArchitecture: amd64\n"
               b"Depends: libc6 (>= 2.38)\n"
               b"Description: FisixOS test package\n"
               b" A small .deb for the FisixOS .deb host test.\n")
    control_tar = gz_tar([("./control", control, 0o644)])
    data_tar = gz_tar([
        ("./usr/share/doc/fisixapp/README.txt",
         b"FISIXAPP TEST PACKAGE\n", 0o644),
        ("./usr/bin/fisixapp.fse", fse, 0o755),
        ("./usr/bin/static-hello", static_elf, 0o755),
        ("./usr/bin/hello", b"placeholder, see deb_host_test.c\n", 0o644),
    ])
    deb = b"!<arch>\n"
    deb += ar_member("debian-binary", b"2.0\n")
    deb += ar_member("control.tar.gz", control_tar)
    deb += ar_member("data.tar.gz", data_tar)
    with open(out, "wb") as f:
        f.write(deb)
    print("wrote %s (%d bytes)" % (out, len(deb)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
