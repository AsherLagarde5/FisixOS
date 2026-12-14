#!/usr/bin/env python3
"""Build FisixOS installer disk images at build time.

The installer must never copy itself while it is running.  Instead the
build produces prebuilt images that the installer loads into RAM, verifies
(SHA-256 plus structure), and raw-writes to the target:

* ``INSTALL.IMG``   -- whole-disk image: protective MBR + GPT with one
  EFI System Partition (ESP) holding a FAT32 filesystem.
* ``PARTITION.IMG`` -- the same FAT32 filesystem alone, with no MBR/GPT,
  for single-partition installs into an existing partition.

Payload (both images): ``\\EFI\\BOOT\\BOOTX64.EFI`` (installed-only
bootloader), ``\\KERNEL.BIN``, ``\\STARTUP.NSH`` and any ``--add`` files
(microkernel servers, original-source apps).  Installer payloads
(``INSTAL.BIN`` / ``INSTALL.IMG``) and ``BOOTNEXT.JSON`` are refused:
the installed system must not contain the installer or a stale
boot-next request.

Everything is Python standard library only; the FAT32 filesystem and the
GPT are written by this file, so there is no mkfs/mtools dependency.

Determinism: file timestamps are fixed (1980-01-01), allocation order is
sorted by destination path, and the GPT disk/partition GUIDs and the FAT
volume id are derived from a SHA-256 over the sorted destination paths
and file contents.  Identical inputs therefore produce identical images.

Names: every path component must fit FAT 8.3 (1-8 chars, optional
1-3 char extension; letters, digits, ``_`` and ``-``).  Input is
upper-cased; anything that does not fit is an error, never truncated.

Each output gets a ``<out>.sha256`` sidecar in sha256sum format:
``"<hex>  <basename>\\n"``.

Usage:
    python3 make_install_image.py --out INSTALL.IMG \\
        --partition-out PARTITION.IMG --efi BOOTX64.EFI \\
        --kernel kernel.bin [--startup startup.nsh] \\
        [--add SRC:DEST]... [--size-mib N] [--partition-size-mib N] \\
        [--volume-label FISIXOS]
    python3 make_install_image.py --verify INSTALL.IMG
    python3 make_install_image.py --verify PARTITION.IMG
"""

import argparse
import hashlib
import os
import struct
import sys
import uuid
import zlib

SECTOR = 512
ESP_TYPE_GUID = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
PARTITION_NAME = "FisixOS ESP"
PARTITION_FIRST_LBA = 2048          # 1 MiB alignment
GPT_ENTRIES = 128
GPT_ENTRY_SIZE = 128
GPT_ENTRIES_SECTORS = GPT_ENTRIES * GPT_ENTRY_SIZE // SECTOR   # 32
MIN_SIZE_MIB = 64
DEFAULT_STARTUP = b"\\EFI\\BOOT\\BOOTX64.EFI\r\n"
FORBIDDEN_NAMES = {"BOOTNEXT.JSON", "INSTAL.BIN", "INSTALL.IMG"}
RESERVED_83 = {"CON", "PRN", "AUX", "NUL"} | {
    "%s%d" % (p, i) for p in ("COM", "LPT") for i in range(1, 10)
}
_NAME_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")


class ImageError(Exception):
    """Any user-facing build/verify failure."""


# --------------------------------------------------------------------------
# 8.3 names and payload assembly
# --------------------------------------------------------------------------

def validate_component(component):
    """Upper-case and validate one 8.3 path component; return it."""
    comp = component.upper()
    if comp in ("", ".", ".."):
        raise ImageError("invalid path component: %r" % (component,))
    if comp.count(".") > 1:
        raise ImageError("not an 8.3 name (too many dots): %r" % (component,))
    if "." in comp:
        name, ext = comp.split(".")
        if not ext:
            raise ImageError("not an 8.3 name (empty extension): %r"
                             % (component,))
    else:
        name, ext = comp, ""
    if not (1 <= len(name) <= 8) or len(ext) > 3:
        raise ImageError(
            "not an 8.3 name (max 8 chars + 3 char extension): %r"
            % (component,))
    if any(c not in _NAME_CHARS for c in name + ext):
        raise ImageError(
            "not an 8.3 name (letters, digits, '_' and '-' only): %r"
            % (component,))
    if name in RESERVED_83:
        raise ImageError("reserved DOS device name: %r" % (component,))
    return comp


def normalize_dest(dest):
    """Normalize a destination path to a tuple of 8.3 components."""
    parts = dest.replace("\\", "/").strip("/").split("/")
    comps = tuple(validate_component(p) for p in parts if p != "")
    if not comps:
        raise ImageError("empty destination path: %r" % (dest,))
    if comps[-1] in FORBIDDEN_NAMES:
        raise ImageError(
            "refusing to embed %s: installer payloads and BOOTNEXT.JSON "
            "must never be inside the installed image" % comps[-1])
    return comps


def validate_volume_label(label):
    label = label.upper()
    if not (1 <= len(label) <= 11):
        raise ImageError("volume label must be 1-11 characters: %r" % label)
    if any(c not in _NAME_CHARS and c != " " for c in label):
        raise ImageError("volume label has invalid characters: %r" % label)
    return label


def collect_payload(efi_path, kernel_path, startup_path, adds):
    """Return {dest_tuple: bytes} for the installed payload."""
    def read(path, what):
        try:
            with open(path, "rb") as fh:
                return fh.read()
        except OSError as exc:
            raise ImageError("cannot read %s %r: %s" % (what, path, exc))

    files = {}
    files[("EFI", "BOOT", "BOOTX64.EFI")] = read(efi_path, "EFI bootloader")
    files[("KERNEL.BIN",)] = read(kernel_path, "kernel")
    if startup_path:
        files[("STARTUP.NSH",)] = read(startup_path, "startup script")
    else:
        files[("STARTUP.NSH",)] = DEFAULT_STARTUP
    for spec in adds:
        if ":" not in spec:
            raise ImageError("--add expects SRC:DEST, got %r" % (spec,))
        src, dest = spec.rsplit(":", 1)
        comps = normalize_dest(dest)
        if comps in files:
            raise ImageError("duplicate destination: %s" % "/".join(comps))
        files[comps] = read(src, "--add source")
    return files


def content_hash(files):
    """SHA-256 over sorted destination paths and contents (for GUIDs)."""
    h = hashlib.sha256()
    for comps in sorted(files):
        h.update("/".join(comps).encode("ascii"))
        h.update(b"\0")
        h.update(struct.pack("<Q", len(files[comps])))
        h.update(files[comps])
    return h.digest()


def derived_guid(tag, digest):
    """Deterministic GUID from the content hash, in GPT (bytes_le) form."""
    raw = bytearray(hashlib.sha256(tag + digest).digest()[:16])
    raw[6] = (raw[6] & 0x0F) | 0x40        # version 4 layout
    raw[8] = (raw[8] & 0x3F) | 0x80        # RFC 4122 variant
    return uuid.UUID(bytes=bytes(raw)).bytes_le


# --------------------------------------------------------------------------
# FAT32 writer
# --------------------------------------------------------------------------

class _Node(object):
    __slots__ = ("name", "is_dir", "data", "children", "cluster", "clusters")

    def __init__(self, name, is_dir, data=b""):
        self.name = name
        self.is_dir = is_dir
        self.data = data
        self.children = {}
        self.cluster = 0
        self.clusters = 0


def _build_tree(files):
    root = _Node("", True)
    for comps in sorted(files):
        node = root
        for comp in comps[:-1]:
            child = node.children.get(comp)
            if child is None:
                child = _Node(comp, True)
                node.children[comp] = child
            elif not child.is_dir:
                raise ImageError("path component is a file, not a "
                                 "directory: %s" % comp)
            node = child
        leaf = comps[-1]
        if leaf in node.children:
            raise ImageError("duplicate destination: %s" % "/".join(comps))
        node.children[leaf] = _Node(leaf, False, files[comps])
    return root


def _sectors_per_cluster(partition_sectors):
    mib = partition_sectors * SECTOR // (1024 * 1024)
    if mib <= 256:
        return 1
    if mib <= 512:
        return 2
    if mib <= 1024:
        return 4
    return 8


def _fat_layout(partition_sectors):
    """Return (spc, reserved, fat_sectors, data_clusters)."""
    spc = _sectors_per_cluster(partition_sectors)
    reserved = 32
    fat_sectors = 1
    while True:
        data_sectors = partition_sectors - reserved - 2 * fat_sectors
        clusters = data_sectors // spc
        needed = ((clusters + 2) * 4 + SECTOR - 1) // SECTOR
        if needed <= fat_sectors:
            return spc, reserved, fat_sectors, clusters
        fat_sectors = needed


def _clusters_needed(root, cluster_bytes):
    total = 0

    def visit(node, is_root):
        nonlocal total
        if node.is_dir:
            entries = len(node.children) + (1 if is_root else 2)
            node.clusters = max(1, (entries * 32 + cluster_bytes - 1)
                                // cluster_bytes)
        else:
            node.clusters = (len(node.data) + cluster_bytes - 1) \
                // cluster_bytes
        total += node.clusters
        for child in node.children.values():
            visit(child, False)

    visit(root, True)
    return total


def _name83(component):
    if "." in component:
        name, ext = component.split(".")
    else:
        name, ext = component, ""
    return (name.ljust(8) + ext.ljust(3)).encode("ascii")


# Fixed timestamp: 1980-01-01 00:00:00, for reproducible images.
_FAT_TIME = 0
_FAT_DATE = (0 << 9) | (1 << 5) | 1


def _dir_entry(name11, attr, cluster, size):
    entry = bytearray(32)
    entry[0:11] = name11
    entry[11] = attr
    struct.pack_into("<H", entry, 14, _FAT_TIME)    # creation time
    struct.pack_into("<H", entry, 16, _FAT_DATE)    # creation date
    struct.pack_into("<H", entry, 18, _FAT_DATE)    # access date
    struct.pack_into("<H", entry, 20, (cluster >> 16) & 0xFFFF)
    struct.pack_into("<H", entry, 22, _FAT_TIME)    # write time
    struct.pack_into("<H", entry, 24, _FAT_DATE)    # write date
    struct.pack_into("<H", entry, 26, cluster & 0xFFFF)
    struct.pack_into("<I", entry, 28, size)
    return bytes(entry)


def build_fat32(partition_sectors, hidden_sectors, files, volume_label,
                volume_id):
    """Return the FAT32 filesystem image as bytes.

    ``hidden_sectors`` is the partition's first LBA on disk (0 for a
    standalone PARTITION.IMG).
    """
    spc, reserved, fat_sectors, data_clusters = _fat_layout(partition_sectors)
    cluster_bytes = spc * SECTOR
    root = _build_tree(files)
    needed = _clusters_needed(root, cluster_bytes)
    if needed > data_clusters:
        raise ImageError(
            "payload needs %d clusters but the filesystem only has %d; "
            "increase the image size" % (needed, data_clusters))

    # Allocate clusters: root first (cluster 2), then depth-first in
    # sorted order, so the layout is deterministic.
    next_cluster = [2]

    def allocate(node):
        if node.clusters:
            node.cluster = next_cluster[0]
            next_cluster[0] += node.clusters
        for name in sorted(node.children):
            allocate(node.children[name])

    allocate(root)
    used_clusters = next_cluster[0] - 2

    fat = [0] * (data_clusters + 2)
    fat[0] = 0x0FFFFFF8                     # media descriptor F8
    fat[1] = 0x0FFFFFFF                     # end-of-chain + clean flags

    def chain(node):
        for i in range(node.clusters):
            cluster = node.cluster + i
            fat[cluster] = cluster + 1 if i + 1 < node.clusters \
                else 0x0FFFFFFF
        for child in node.children.values():
            chain(child)

    chain(root)
    fat_bytes = struct.pack("<%dI" % len(fat), *fat)
    fat_bytes = fat_bytes.ljust(fat_sectors * SECTOR, b"\0")

    image = bytearray(partition_sectors * SECTOR)
    data_offset = (reserved + 2 * fat_sectors) * SECTOR

    def cluster_offset(cluster):
        return data_offset + (cluster - 2) * cluster_bytes

    def write_dir(node, parent_cluster, is_root):
        entries = []
        if is_root:
            entries.append(_dir_entry(
                volume_label.ljust(11).encode("ascii"), 0x08, 0, 0))
        else:
            entries.append(_dir_entry(b".          ", 0x10, node.cluster, 0))
            entries.append(_dir_entry(b"..         ", 0x10,
                                      parent_cluster, 0))
        for name in sorted(node.children):
            child = node.children[name]
            entries.append(_dir_entry(
                _name83(name), 0x10 if child.is_dir else 0x20,
                child.cluster, 0 if child.is_dir else len(child.data)))
        blob = b"".join(entries)
        off = cluster_offset(node.cluster)
        image[off:off + len(blob)] = blob
        for child in node.children.values():
            if child.is_dir:
                # ".." of a child of the root points at cluster 0.
                write_dir(child, 0 if is_root else node.cluster, False)
            elif child.data:
                off = cluster_offset(child.cluster)
                image[off:off + len(child.data)] = child.data

    write_dir(root, 0, True)

    # Boot sector / BPB.
    boot = bytearray(SECTOR)
    boot[0:3] = b"\xeb\x58\x90"
    boot[3:11] = b"FISIXOS "
    struct.pack_into("<H", boot, 11, SECTOR)            # bytes/sector
    boot[13] = spc                                      # sectors/cluster
    struct.pack_into("<H", boot, 14, reserved)          # reserved sectors
    boot[16] = 2                                        # FATs
    struct.pack_into("<H", boot, 17, 0)                 # root entries (0)
    struct.pack_into("<H", boot, 19, 0)                 # total16
    boot[21] = 0xF8                                     # media
    struct.pack_into("<H", boot, 22, 0)                 # FAT16 size
    struct.pack_into("<H", boot, 24, 63)                # sectors/track
    struct.pack_into("<H", boot, 26, 255)               # heads
    struct.pack_into("<I", boot, 28, hidden_sectors)
    struct.pack_into("<I", boot, 32, partition_sectors)  # total32
    struct.pack_into("<I", boot, 36, fat_sectors)       # FAT32 size
    struct.pack_into("<H", boot, 40, 0)                 # ext flags
    struct.pack_into("<H", boot, 42, 0)                 # FS version
    struct.pack_into("<I", boot, 44, 2)                 # root cluster
    struct.pack_into("<H", boot, 48, 1)                 # FSInfo sector
    struct.pack_into("<H", boot, 50, 6)                 # backup boot sector
    boot[64] = 0x80                                     # drive number
    boot[66] = 0x29                                     # extended boot sig
    struct.pack_into("<I", boot, 67, volume_id)
    boot[71:82] = volume_label.ljust(11).encode("ascii")
    boot[82:90] = b"FAT32   "
    boot[510:512] = b"\x55\xaa"

    fsinfo = bytearray(SECTOR)
    struct.pack_into("<I", fsinfo, 0, 0x41615252)
    struct.pack_into("<I", fsinfo, 484, 0x61417272)
    struct.pack_into("<I", fsinfo, 488, data_clusters - used_clusters)
    struct.pack_into("<I", fsinfo, 492, next_cluster[0])
    struct.pack_into("<I", fsinfo, 508, 0xAA550000)

    image[0:SECTOR] = boot
    image[SECTOR:2 * SECTOR] = fsinfo
    image[6 * SECTOR:7 * SECTOR] = boot          # backup boot sector
    image[7 * SECTOR:8 * SECTOR] = fsinfo        # backup FSInfo
    fat_offset = reserved * SECTOR
    image[fat_offset:fat_offset + len(fat_bytes)] = fat_bytes
    image[fat_offset + fat_sectors * SECTOR:
          fat_offset + 2 * fat_sectors * SECTOR] = fat_bytes
    return bytes(image)


def _fits(partition_sectors, files):
    spc, _reserved, _fat_sectors, data_clusters = _fat_layout(
        partition_sectors)
    root = _build_tree(files)
    return _clusters_needed(root, spc * SECTOR) <= data_clusters


def _choose_size_mib(files, requested_mib, what):
    """Smallest size (MiB, at least MIN_SIZE_MIB) that fits, or the
    requested size after checking that it fits."""
    payload = sum(len(data) for data in files.values())
    if requested_mib is not None:
        if requested_mib < MIN_SIZE_MIB:
            raise ImageError("%s size must be at least %d MiB"
                             % (what, MIN_SIZE_MIB))
        return requested_mib
    size = max(MIN_SIZE_MIB,
               (payload + 16 * 1024 * 1024 + 1024 * 1024 - 1)
               // (1024 * 1024))
    return size


# --------------------------------------------------------------------------
# GPT whole-disk image
# --------------------------------------------------------------------------

def _gpt_header(my_lba, alternate_lba, first_usable, last_usable,
                disk_guid, entries_lba, entries_crc):
    header = bytearray(SECTOR)
    header[0:8] = b"EFI PART"
    struct.pack_into("<I", header, 8, 0x00010000)       # revision 1.0
    struct.pack_into("<I", header, 12, 92)              # header size
    struct.pack_into("<Q", header, 24, my_lba)
    struct.pack_into("<Q", header, 32, alternate_lba)
    struct.pack_into("<Q", header, 40, first_usable)
    struct.pack_into("<Q", header, 48, last_usable)
    header[56:72] = disk_guid
    struct.pack_into("<Q", header, 72, entries_lba)
    struct.pack_into("<I", header, 80, GPT_ENTRIES)
    struct.pack_into("<I", header, 84, GPT_ENTRY_SIZE)
    struct.pack_into("<I", header, 88, entries_crc)
    crc = zlib.crc32(bytes(header[:92])) & 0xFFFFFFFF
    struct.pack_into("<I", header, 16, crc)
    return bytes(header)


def build_disk_image(files, volume_label, size_mib=None):
    """Return (image_bytes, esp_first_lba, esp_sectors)."""
    digest = content_hash(files)
    volume_id = struct.unpack("<I", digest[:4])[0]
    explicit = size_mib is not None
    while True:
        size_mib = _choose_size_mib(files, size_mib, "disk image")
        total_sectors = size_mib * 1024 * 1024 // SECTOR
        esp_first = PARTITION_FIRST_LBA
        esp_last = total_sectors - GPT_ENTRIES_SECTORS - 2
        esp_sectors = esp_last - esp_first + 1
        if _fits(esp_sectors, files):
            break
        if explicit:
            raise ImageError(
                "payload does not fit in a %d MiB disk image; "
                "increase --size-mib" % size_mib)
        size_mib += 16

    fat = build_fat32(esp_sectors, esp_first, files, volume_label, volume_id)
    image = bytearray(total_sectors * SECTOR)

    # Protective MBR.
    mbr = bytearray(SECTOR)
    entry = 446
    mbr[entry + 1:entry + 4] = b"\x00\x02\x00"          # starting CHS
    mbr[entry + 4] = 0xEE                               # GPT protective
    mbr[entry + 5:entry + 8] = b"\xff\xff\xff"          # ending CHS
    struct.pack_into("<I", mbr, entry + 8, 1)
    struct.pack_into("<I", mbr, entry + 12,
                     min(total_sectors - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xaa"
    image[0:SECTOR] = mbr

    # Partition entries (one ESP, the rest zero).
    entries = bytearray(GPT_ENTRIES * GPT_ENTRY_SIZE)
    entries[0:16] = uuid.UUID(ESP_TYPE_GUID).bytes_le
    entries[16:32] = derived_guid(b"FisixOS ESP partition GUID", digest)
    struct.pack_into("<Q", entries, 32, esp_first)
    struct.pack_into("<Q", entries, 40, esp_last)
    struct.pack_into("<Q", entries, 48, 0)              # attributes
    name = PARTITION_NAME.encode("utf-16-le")
    entries[56:56 + len(name)] = name
    entries_crc = zlib.crc32(bytes(entries)) & 0xFFFFFFFF
    disk_guid = derived_guid(b"FisixOS disk GUID", digest)
    first_usable = 2 + GPT_ENTRIES_SECTORS
    last_usable = total_sectors - GPT_ENTRIES_SECTORS - 2

    primary = _gpt_header(1, total_sectors - 1, first_usable, last_usable,
                          disk_guid, 2, entries_crc)
    backup_entries_lba = total_sectors - 1 - GPT_ENTRIES_SECTORS
    backup = _gpt_header(total_sectors - 1, 1, first_usable, last_usable,
                         disk_guid, backup_entries_lba, entries_crc)
    image[SECTOR:2 * SECTOR] = primary
    image[2 * SECTOR:2 * SECTOR + len(entries)] = entries
    image[backup_entries_lba * SECTOR:
          backup_entries_lba * SECTOR + len(entries)] = entries
    image[(total_sectors - 1) * SECTOR:total_sectors * SECTOR] = backup
    image[esp_first * SECTOR:esp_first * SECTOR + len(fat)] = fat
    return bytes(image), esp_first, esp_sectors


def build_partition_image(files, volume_label, size_mib=None):
    """Return the standalone FAT32 partition image bytes (no MBR/GPT)."""
    digest = content_hash(files)
    volume_id = struct.unpack("<I", digest[:4])[0]
    explicit = size_mib is not None
    while True:
        size_mib = _choose_size_mib(files, size_mib, "partition image")
        sectors = size_mib * 1024 * 1024 // SECTOR
        if _fits(sectors, files):
            break
        if explicit:
            raise ImageError(
                "payload does not fit in a %d MiB partition image; "
                "increase --partition-size-mib" % size_mib)
        size_mib += 16
    return build_fat32(sectors, 0, files, volume_label, volume_id)


def write_with_sidecar(path, data):
    """Write image + '<path>.sha256' sidecar; return the hex digest."""
    digest = hashlib.sha256(data).hexdigest()
    with open(path, "wb") as fh:
        fh.write(data)
    with open(path + ".sha256", "w") as fh:
        fh.write("%s  %s\n" % (digest, os.path.basename(path)))
    return digest


def build_install_images(efi_path, kernel_path, startup_path, adds,
                         volume_label, out_path=None, partition_out=None,
                         size_mib=None, partition_size_mib=None):
    """Build the requested images; return {path: (size, sha256hex)}."""
    files = collect_payload(efi_path, kernel_path, startup_path, adds)
    label = validate_volume_label(volume_label)
    results = {}
    if out_path:
        image, _first, _sectors = build_disk_image(files, label, size_mib)
        results[out_path] = (len(image), write_with_sidecar(out_path, image))
    if partition_out:
        image = build_partition_image(files, label, partition_size_mib)
        results[partition_out] = (len(image),
                                  write_with_sidecar(partition_out, image))
    return results


# --------------------------------------------------------------------------
# Verification
# --------------------------------------------------------------------------

def _check(condition, message):
    if not condition:
        raise ImageError(message)


def _verify_gpt(data):
    """Validate GPT structure; return (esp_first_lba, esp_sectors)."""
    _check(len(data) % SECTOR == 0, "image size is not a multiple of 512")
    total_sectors = len(data) // SECTOR
    _check(total_sectors > 2 + 2 * GPT_ENTRIES_SECTORS,
           "image too small for GPT")
    _check(data[510:512] == b"\x55\xaa", "protective MBR signature missing")
    types = [data[446 + 16 * i + 4] for i in range(4)]
    _check(0xEE in types, "protective MBR has no 0xEE partition")

    def read_header(lba, what):
        off = lba * SECTOR
        header = data[off:off + SECTOR]
        _check(header[0:8] == b"EFI PART", "%s GPT signature missing" % what)
        revision, header_size, crc = struct.unpack_from("<III", header, 8)
        _check(revision == 0x00010000, "%s GPT revision is not 1.0" % what)
        _check(92 <= header_size <= SECTOR,
               "%s GPT header size invalid" % what)
        zeroed = bytearray(header[:header_size])
        struct.pack_into("<I", zeroed, 16, 0)
        _check(zlib.crc32(bytes(zeroed)) & 0xFFFFFFFF == crc,
               "%s GPT header CRC mismatch" % what)
        my_lba, alternate = struct.unpack_from("<QQ", header, 24)
        _check(my_lba == lba, "%s GPT my-LBA mismatch" % what)
        entries_lba, = struct.unpack_from("<Q", header, 72)
        count, entry_size, entries_crc = struct.unpack_from(
            "<III", header, 80)
        _check(entry_size >= 128, "%s GPT entry size too small" % what)
        entries = data[entries_lba * SECTOR:
                       entries_lba * SECTOR + count * entry_size]
        _check(len(entries) == count * entry_size,
               "%s GPT entries run past end of image" % what)
        _check(zlib.crc32(entries) & 0xFFFFFFFF == entries_crc,
               "%s GPT entries CRC mismatch" % what)
        return alternate, entries, count, entry_size

    alternate, entries, count, entry_size = read_header(1, "primary")
    _check(alternate == total_sectors - 1,
           "GPT alternate LBA is not the last sector")
    read_header(alternate, "backup")

    esp = None
    for i in range(count):
        entry = entries[i * entry_size:(i + 1) * entry_size]
        if entry[0:16] == uuid.UUID(ESP_TYPE_GUID).bytes_le:
            first, last = struct.unpack_from("<QQ", entry, 32)
            esp = (first, last)
            break
    _check(esp is not None, "no EFI System Partition in GPT")
    first, last = esp
    _check(0 < first <= last < total_sectors,
           "ESP range is outside the image")
    return first, last - first + 1


def _verify_fat32(data, offset, partition_sectors):
    """Validate the FAT32 filesystem at offset; return sorted file list
    (paths with '/' separators)."""
    boot = data[offset:offset + SECTOR]
    _check(len(boot) == SECTOR, "filesystem truncated")
    _check(boot[510:512] == b"\x55\xaa", "FAT boot sector signature missing")
    _check(boot[82:90] == b"FAT32   ", "not a FAT32 filesystem")
    bytes_per_sector, = struct.unpack_from("<H", boot, 11)
    spc = boot[13]
    reserved, = struct.unpack_from("<H", boot, 14)
    nfats = boot[16]
    total32, = struct.unpack_from("<I", boot, 32)
    fat_sectors, = struct.unpack_from("<I", boot, 36)
    root_cluster, = struct.unpack_from("<I", boot, 44)
    _check(bytes_per_sector == SECTOR, "FAT bytes/sector is not 512")
    _check(spc > 0 and (spc & (spc - 1)) == 0,
           "FAT sectors/cluster is not a power of two")
    _check(reserved >= 8 and nfats >= 1 and fat_sectors > 0,
           "FAT layout fields invalid")
    _check(total32 == partition_sectors,
           "FAT total sectors (%d) != partition sectors (%d)"
           % (total32, partition_sectors))
    _check(root_cluster >= 2, "FAT root cluster invalid")
    fsinfo = data[offset + SECTOR:offset + 2 * SECTOR]
    _check(struct.unpack_from("<I", fsinfo, 0)[0] == 0x41615252
           and struct.unpack_from("<I", fsinfo, 484)[0] == 0x61417272,
           "FAT FSInfo signatures missing")
    backup = data[offset + 6 * SECTOR:offset + 7 * SECTOR]
    _check(backup[510:512] == b"\x55\xaa"
           and backup[82:90] == b"FAT32   ",
           "FAT backup boot sector invalid")

    fat_offset = offset + reserved * SECTOR
    fat = struct.unpack_from("<%dI" % (fat_sectors * SECTOR // 4),
                             data, fat_offset)
    data_offset = offset + (reserved + nfats * fat_sectors) * SECTOR
    data_clusters = (partition_sectors - reserved
                     - nfats * fat_sectors) // spc
    cluster_bytes = spc * SECTOR

    def chain_bytes(first_cluster, what):
        out = bytearray()
        seen = set()
        cluster = first_cluster
        while 2 <= cluster < 0x0FFFFFF8:
            _check(cluster not in seen, "FAT chain loop in %s" % what)
            _check(cluster - 2 < data_clusters,
                   "FAT chain out of bounds in %s" % what)
            seen.add(cluster)
            off = data_offset + (cluster - 2) * cluster_bytes
            out += data[off:off + cluster_bytes]
            cluster = fat[cluster] & 0x0FFFFFFF
        return bytes(out)

    files = []

    def walk(cluster, prefix):
        blob = chain_bytes(cluster, prefix or "/")
        for i in range(0, len(blob), 32):
            entry = blob[i:i + 32]
            if entry[0] == 0x00:
                return
            if entry[0] == 0xE5 or entry[11] == 0x0F:   # deleted / LFN
                continue
            name = entry[0:8].decode("ascii", "replace").rstrip()
            ext = entry[8:11].decode("ascii", "replace").rstrip()
            display = name + ("." + ext if ext else "")
            if entry[11] & 0x08:                        # volume label
                continue
            if display in (".", ".."):
                continue
            first_cluster = (struct.unpack_from("<H", entry, 20)[0] << 16) \
                | struct.unpack_from("<H", entry, 26)[0]
            path = prefix + "/" + display if prefix else display
            if entry[11] & 0x10:
                walk(first_cluster, path)
            else:
                _check(display not in FORBIDDEN_NAMES,
                       "forbidden file inside image: %s" % path)
                size, = struct.unpack_from("<I", entry, 28)
                if size:
                    _check(first_cluster >= 2,
                           "file %s has size but no cluster" % path)
                    chain_bytes(first_cluster, path)
                files.append(path)

    walk(root_cluster, "")
    return sorted(files)


def verify_image(path):
    """Verify an INSTALL.IMG or PARTITION.IMG.

    Detects whole-disk (GPT) vs partition (bare FAT32) by signature,
    checks structure and the sidecar hash when present.  Returns
    (kind, [file paths]) where kind is "gpt" or "partition".
    Raises ImageError on any corruption.
    """
    try:
        with open(path, "rb") as fh:
            data = fh.read()
    except OSError as exc:
        raise ImageError("cannot read %r: %s" % (path, exc))
    _check(len(data) >= SECTOR and len(data) % SECTOR == 0,
           "image size is not a nonzero multiple of 512")

    sidecar = path + ".sha256"
    if os.path.exists(sidecar):
        with open(sidecar) as fh:
            fields = fh.read().split()
        _check(fields, "sidecar %s is empty" % sidecar)
        actual = hashlib.sha256(data).hexdigest()
        _check(fields[0].lower() == actual,
               "SHA-256 mismatch with sidecar (image is corrupt)")

    if data[SECTOR:SECTOR + 8] == b"EFI PART":
        esp_first, esp_sectors = _verify_gpt(data)
        files = _verify_fat32(data, esp_first * SECTOR, esp_sectors)
        kind = "gpt"
    elif data[82:90] == b"FAT32   " and data[510:512] == b"\x55\xaa":
        files = _verify_fat32(data, 0, len(data) // SECTOR)
        kind = "partition"
    else:
        raise ImageError(
            "unrecognized image: neither GPT (EFI PART at LBA 1) nor "
            "FAT32 partition image")
    for required in ("EFI/BOOT/BOOTX64.EFI", "KERNEL.BIN", "STARTUP.NSH"):
        _check(required in files, "required file missing: %s" % required)
    return kind, files


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------

def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Build/verify FisixOS INSTALL.IMG and PARTITION.IMG")
    parser.add_argument("--out", help="whole-disk GPT image to write")
    parser.add_argument("--partition-out",
                        help="standalone FAT32 partition image to write")
    parser.add_argument("--efi", help="installed-only BOOTX64.EFI")
    parser.add_argument("--kernel", help="kernel binary (KERNEL.BIN)")
    parser.add_argument("--startup", help="STARTUP.NSH contents "
                                          "(default: boot BOOTX64.EFI)")
    parser.add_argument("--add", action="append", default=[],
                        metavar="SRC:DEST",
                        help="extra file, e.g. server.efi:FISIXOS/SERVER.EFI")
    parser.add_argument("--size-mib", type=int,
                        help="whole-disk image size (default: smallest "
                             "that fits, min %d MiB)" % MIN_SIZE_MIB)
    parser.add_argument("--partition-size-mib", type=int,
                        help="partition image size (default: smallest "
                             "that fits, min %d MiB)" % MIN_SIZE_MIB)
    parser.add_argument("--volume-label", default="FISIXOS")
    parser.add_argument("--verify", metavar="IMAGE",
                        help="verify an INSTALL.IMG or PARTITION.IMG")
    args = parser.parse_args(argv)

    try:
        if args.verify:
            kind, files = verify_image(args.verify)
            print("%s: OK (%s image)" % (args.verify, kind))
            for name in files:
                print("  %s" % name)
            return 0
        if not args.out and not args.partition_out:
            parser.error("one of --out or --partition-out is required")
        if not args.efi or not args.kernel:
            parser.error("--efi and --kernel are required")
        results = build_install_images(
            args.efi, args.kernel, args.startup, args.add,
            args.volume_label, out_path=args.out,
            partition_out=args.partition_out, size_mib=args.size_mib,
            partition_size_mib=args.partition_size_mib)
        for path in sorted(results):
            size, digest = results[path]
            print("%s: %d bytes, sha256 %s" % (path, size, digest))
        return 0
    except ImageError as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
