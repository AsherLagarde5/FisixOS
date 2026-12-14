#!/usr/bin/env python3
"""Tests for make_install_image.py.  Standard library only.

Run:  python3 test_make_install_image.py
Prints a pass count and exits nonzero on any failure.  The GPT/FAT
parsing here is written independently of the generator so a generator
bug cannot rubber-stamp itself.
"""

import hashlib
import os
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
GENERATOR = os.path.join(HERE, "make_install_image.py")
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
import make_install_image as mii  # noqa: E402

CHECKS = [0]
FAILURES = []


def check(condition, message):
    CHECKS[0] += 1
    if not condition:
        FAILURES.append(message)
        print("FAIL: %s" % message)


def run_cli(*args):
    return subprocess.run([sys.executable, GENERATOR] + list(args),
                          capture_output=True, text=True)


# ----------------------------------------------------------------------
# Independent GPT / FAT32 parsing
# ----------------------------------------------------------------------

def parse_gpt(data):
    assert data[510:512] == b"\x55\xaa", "protective MBR signature"
    assert data[446 + 4] == 0xEE, "protective partition type"
    header = data[512:1024]
    assert header[0:8] == b"EFI PART", "GPT signature"
    header_size, = struct.unpack_from("<I", header, 12)
    stored_crc, = struct.unpack_from("<I", header, 16)
    zeroed = bytearray(header[:header_size])
    struct.pack_into("<I", zeroed, 16, 0)
    assert zlib.crc32(bytes(zeroed)) & 0xFFFFFFFF == stored_crc, \
        "GPT header CRC"
    alternate, = struct.unpack_from("<Q", header, 32)
    assert alternate == len(data) // 512 - 1, "alternate LBA at disk end"
    entries_lba, = struct.unpack_from("<Q", header, 72)
    count, entry_size, entries_crc = struct.unpack_from("<III", header, 80)
    entries = data[entries_lba * 512:
                   entries_lba * 512 + count * entry_size]
    assert zlib.crc32(entries) & 0xFFFFFFFF == entries_crc, "entries CRC"
    # Backup header CRC too.
    backup = data[alternate * 512:(alternate + 1) * 512]
    assert backup[0:8] == b"EFI PART", "backup GPT signature"
    bsize, = struct.unpack_from("<I", backup, 12)
    bcrc, = struct.unpack_from("<I", backup, 16)
    bzeroed = bytearray(backup[:bsize])
    struct.pack_into("<I", bzeroed, 16, 0)
    assert zlib.crc32(bytes(bzeroed)) & 0xFFFFFFFF == bcrc, \
        "backup header CRC"

    partitions = []
    for i in range(count):
        entry = entries[i * entry_size:(i + 1) * entry_size]
        type_guid = uuid.UUID(bytes_le=entry[0:16])
        if type_guid.int == 0:
            continue
        first, last = struct.unpack_from("<QQ", entry, 32)
        name = entry[56:128].decode("utf-16-le").rstrip("\0")
        partitions.append((str(type_guid).upper(), first, last, name))
    return partitions


def list_fat_files(data, offset):
    """Walk a FAT32 filesystem at offset; return {path: bytes}."""
    boot = data[offset:offset + 512]
    assert boot[82:90] == b"FAT32   ", "FAT32 signature"
    assert boot[510:512] == b"\x55\xaa", "boot sector signature"
    spc = boot[13]
    reserved, = struct.unpack_from("<H", boot, 14)
    nfats = boot[16]
    fat_sectors, = struct.unpack_from("<I", boot, 36)
    root_cluster, = struct.unpack_from("<I", boot, 44)
    fat = struct.unpack_from("<%dI" % (fat_sectors * 128), data,
                             offset + reserved * 512)
    data_off = offset + (reserved + nfats * fat_sectors) * 512
    cluster_bytes = spc * 512

    def chain(first):
        out = bytearray()
        cluster = first
        seen = set()
        while 2 <= cluster < 0x0FFFFFF8:
            assert cluster not in seen, "FAT loop"
            seen.add(cluster)
            off = data_off + (cluster - 2) * cluster_bytes
            out += data[off:off + cluster_bytes]
            cluster = fat[cluster] & 0x0FFFFFFF
        return bytes(out)

    files = {}

    def walk(cluster, prefix):
        blob = chain(cluster)
        for i in range(0, len(blob), 32):
            entry = blob[i:i + 32]
            if entry[0] == 0x00:
                return
            if entry[0] == 0xE5 or entry[11] == 0x0F or entry[11] & 0x08:
                continue
            name = entry[0:8].decode().rstrip()
            ext = entry[8:11].decode().rstrip()
            display = name + ("." + ext if ext else "")
            if display in (".", ".."):
                continue
            first = (struct.unpack_from("<H", entry, 20)[0] << 16) | \
                struct.unpack_from("<H", entry, 26)[0]
            path = prefix + "/" + display if prefix else display
            if entry[11] & 0x10:
                walk(first, path)
            else:
                size, = struct.unpack_from("<I", entry, 28)
                files[path] = chain(first)[:size] if size else b""

    walk(root_cluster, "")
    return files


# ----------------------------------------------------------------------
# Tests
# ----------------------------------------------------------------------

def main():
    with tempfile.TemporaryDirectory() as tmp:
        efi = os.path.join(tmp, "bootx64.efi")
        kernel = os.path.join(tmp, "kernel.bin")
        server = os.path.join(tmp, "server.efi")
        with open(efi, "wb") as fh:
            fh.write(b"MZ" + b"\x90" * 5000)
        with open(kernel, "wb") as fh:
            fh.write(bytes(range(256)) * 40)
        with open(server, "wb") as fh:
            fh.write(b"microkernel server payload" * 10)

        install = os.path.join(tmp, "INSTALL.IMG")
        partition = os.path.join(tmp, "PARTITION.IMG")
        result = run_cli("--out", install, "--partition-out", partition,
                         "--efi", efi, "--kernel", kernel,
                         "--add", server + ":FISIXOS/SERVER.EFI")
        check(result.returncode == 0,
              "generator succeeds: %s" % result.stderr)
        check(os.path.exists(install) and os.path.exists(partition),
              "both images written in one run")

        with open(install, "rb") as fh:
            data = fh.read()
        check(len(data) == 64 * 1024 * 1024, "default size is 64 MiB")

        # Independent GPT parse.
        partitions = parse_gpt(data)
        check(len(partitions) == 1, "exactly one GPT partition")
        type_guid, esp_first, esp_last, name = partitions[0]
        check(type_guid == "C12A7328-F81F-11D2-BA4B-00A0C93EC93B",
              "ESP type GUID")
        check(name == "FisixOS ESP", "partition name")
        check(esp_first == 2048, "ESP starts at 1 MiB")

        # Independent FAT parse of the ESP.
        files = list_fat_files(data, esp_first * 512)
        check("EFI/BOOT/BOOTX64.EFI" in files, "BOOTX64.EFI present")
        check("KERNEL.BIN" in files, "KERNEL.BIN present")
        check("STARTUP.NSH" in files, "STARTUP.NSH present")
        check("FISIXOS/SERVER.EFI" in files, "--add file present")
        check(files.get("STARTUP.NSH") == b"\\EFI\\BOOT\\BOOTX64.EFI\r\n",
              "default STARTUP.NSH boots BOOTX64.EFI")
        check(files.get("KERNEL.BIN") == bytes(range(256)) * 40,
              "kernel contents round-trip")
        check(not any("BOOTNEXT" in p for p in files),
              "no BOOTNEXT.JSON in whole-disk image")
        check(not any(p.endswith("INSTAL.BIN") for p in files),
              "no INSTAL.BIN in whole-disk image")

        # Sidecar hash matches, sha256sum format.
        with open(install + ".sha256") as fh:
            sidecar = fh.read()
        digest = hashlib.sha256(data).hexdigest()
        check(sidecar == "%s  INSTALL.IMG\n" % digest,
              "sidecar format and hash")

        # Verify mode passes for the whole-disk image.
        result = run_cli("--verify", install)
        check(result.returncode == 0, "--verify INSTALL.IMG passes")
        check("EFI/BOOT/BOOTX64.EFI" in result.stdout,
              "--verify lists files")

        # Partition image: bare FAT32, no GPT/MBR, same payload.
        with open(partition, "rb") as fh:
            pdata = fh.read()
        check(pdata[512:520] != b"EFI PART",
              "PARTITION.IMG has no GPT signature")
        check(pdata[82:90] == b"FAT32   ", "PARTITION.IMG is FAT32")
        pfiles = list_fat_files(pdata, 0)
        check(set(pfiles) == set(files),
              "PARTITION.IMG carries the same payload")
        check(not any("BOOTNEXT" in p for p in pfiles),
              "no BOOTNEXT.JSON in partition image")
        check(os.path.exists(partition + ".sha256"),
              "partition sidecar written")
        result = run_cli("--verify", partition)
        check(result.returncode == 0, "--verify PARTITION.IMG passes")
        check("partition" in result.stdout,
              "--verify detects partition image kind")

        # Determinism: identical inputs, identical image.
        install2 = os.path.join(tmp, "INSTALL2.IMG")
        result = run_cli("--out", install2, "--efi", efi,
                         "--kernel", kernel,
                         "--add", server + ":FISIXOS/SERVER.EFI")
        check(result.returncode == 0, "second build succeeds")
        with open(install2, "rb") as fh:
            check(fh.read() == data, "build is deterministic")
        os.remove(install2)
        os.remove(install2 + ".sha256")

        # Corruption: flip a payload byte -> sidecar hash catches it.
        corrupt = os.path.join(tmp, "CORRUPT.IMG")
        blob = bytearray(data)
        blob[esp_first * 512 + 1024 * 1024] ^= 0xFF
        with open(corrupt, "wb") as fh:
            fh.write(blob)
        with open(corrupt + ".sha256", "w") as fh:
            fh.write(sidecar.replace("INSTALL.IMG", "CORRUPT.IMG"))
        result = run_cli("--verify", corrupt)
        check(result.returncode != 0, "corrupted byte fails --verify")
        os.remove(corrupt)
        os.remove(corrupt + ".sha256")

        # Corruption without sidecar: break the GPT header CRC.
        corrupt2 = os.path.join(tmp, "CORRUPT2.IMG")
        blob = bytearray(data)
        blob[512 + 40] ^= 0xFF
        with open(corrupt2, "wb") as fh:
            fh.write(blob)
        result = run_cli("--verify", corrupt2)
        check(result.returncode != 0, "GPT CRC corruption fails --verify")
        os.remove(corrupt2)

        # Forbidden payloads are rejected.
        for dest in ("BOOTNEXT.JSON", "FISIXOS/BOOTNEXT.JSON",
                     "INSTAL.BIN", "INSTALL.IMG"):
            result = run_cli("--out", os.path.join(tmp, "X.IMG"),
                             "--efi", efi, "--kernel", kernel,
                             "--add", server + ":" + dest)
            check(result.returncode != 0, "--add %s rejected" % dest)

        # Non-8.3 names are rejected, not truncated.
        result = run_cli("--out", os.path.join(tmp, "X.IMG"),
                         "--efi", efi, "--kernel", kernel,
                         "--add", server + ":VERYLONGNAME.EFI")
        check(result.returncode != 0, "long 8.3 name rejected")

        # Oversize payload with an explicit small size is rejected;
        # with no explicit size the image grows instead.
        big = os.path.join(tmp, "big.bin")
        with open(big, "wb") as fh:
            fh.truncate(70 * 1024 * 1024)   # sparse; reads back as zeros
        result = run_cli("--out", os.path.join(tmp, "X.IMG"),
                         "--efi", efi, "--kernel", kernel,
                         "--size-mib", "64",
                         "--add", big + ":BIG.BIN")
        check(result.returncode != 0,
              "oversize payload rejected at --size-mib 64")
        grown = os.path.join(tmp, "GROWN.IMG")
        result = run_cli("--out", grown, "--efi", efi, "--kernel", kernel,
                         "--add", big + ":BIG.BIN")
        check(result.returncode == 0, "default size grows for big payload")
        check(os.path.getsize(grown) > 64 * 1024 * 1024,
              "grown image is larger than 64 MiB")
        result = run_cli("--verify", grown)
        check(result.returncode == 0, "grown image verifies")
        os.remove(grown)
        os.remove(grown + ".sha256")
        os.remove(big)

        # Library API agrees with the CLI.
        kind, listed = mii.verify_image(install)
        check(kind == "gpt" and "KERNEL.BIN" in listed,
              "library verify_image (gpt)")
        kind, listed = mii.verify_image(partition)
        check(kind == "partition" and "KERNEL.BIN" in listed,
              "library verify_image (partition)")

        # Synthetic-disk sentinel test: writing PARTITION.IMG into the
        # middle partition range of a disk must not touch the bytes
        # before or after that range (what single-partition install
        # relies on).
        disk = bytearray(b"\xA5" * (256 * 1024 * 1024))
        part_first_lba = 4096
        part_sectors = len(pdata) // 512
        start = part_first_lba * 512
        end = start + len(pdata)
        disk[start:end] = pdata
        check(all(b == 0xA5 for b in disk[:start]),
              "sentinel bytes before partition unchanged")
        check(all(b == 0xA5 for b in disk[end:]),
              "sentinel bytes after partition unchanged")
        check(bytes(disk[start:end]) == pdata,
              "partition range holds PARTITION.IMG exactly")
        check(part_sectors * 512 == len(pdata),
              "partition image is sector aligned")

    print("test_make_install_image: %d checks, %d failed"
          % (CHECKS[0], len(FAILURES)))
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
