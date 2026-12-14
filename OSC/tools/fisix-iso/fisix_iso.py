#!/usr/bin/env python3
"""fisix-iso: modify a Debian or Ubuntu installer ISO so its setup offers
installing the FisixOS bootloader instead of GRUB.

Windows host tool (also runs anywhere Python 3.8+ runs). Standard
library only; ISO repacking is delegated to xorriso (preferred, replay
mode preserves boot images/Rock Ridge/Joliet/isohybrid exactly) or
oscdimg (Windows ADK). 7-Zip is used only to extract for the oscdimg
path. Nothing is ever downloaded and no binaries are bundled.

Usage:
    fisix-iso modify <debian|ubuntu.iso> [-o out.iso]
                     [--bootloader BOOTX64.EFI] [--first-boot]
                     [--keep-grub | --replace-grub] [--force]
    fisix-iso inspect <image.iso>

The input ISO is never modified in place. The normal installer entry
stays untouched; a clearly labelled entry is added:
    "Install Debian with FisixOS bootloader (instead of GRUB)"
    "Install Ubuntu with FisixOS bootloader (instead of GRUB)"
in both the isolinux (BIOS) and grub.cfg (UEFI) menus where present.

Debian: the new entry loads /fisix/preseed.cfg, which sets
grub-installer/skip + lilo-installer/skip (GRUB is truly never
installed) and a late_command that installs the FisixOS bootloader.
Ubuntu Server: the new entry loads a NoCloud autoinstall seed with
interactive-sections ['*'] (every usual question is still asked) plus
late-commands. Subiquity/curtin has no documented GRUB-skip, so GRUB is
installed by the installer and then displaced by the FisixOS
bootloader; by default GRUB's entry is kept as a fallback. This tool
never claims GRUB was skipped on Ubuntu.

Secure Boot: the FisixOS bootloader is unsigned and will not load
under Secure Boot. See OSC/docs/WINDOWS-ISO-TOOL.md.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

TOOL_VERSION = "1.0"
SECTOR = 2048

MENU_LABEL = {
    "debian": "Install Debian with FisixOS bootloader (instead of GRUB)",
    "ubuntu": "Install Ubuntu with FisixOS bootloader (instead of GRUB)",
}


class FisixIsoError(Exception):
    pass


# --------------------------------------------------------------------------
# Minimal ISO9660 + Joliet + El Torito reader (read-only; used for
# detection, extraction of small config files, and output verification).
# --------------------------------------------------------------------------

def _both_endian_32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


class IsoEntry:
    __slots__ = ("path", "extent", "size", "is_dir")

    def __init__(self, path, extent, size, is_dir):
        self.path = path
        self.extent = extent
        self.size = size
        self.is_dir = is_dir

    def __repr__(self):
        return "<IsoEntry %s %d@%d%s>" % (
            self.path, self.size, self.extent, "/" if self.is_dir else "")


class IsoImage:
    def __init__(self, path):
        self.path = path
        self.volume_label = ""
        self.entries = {}          # normalized path -> IsoEntry
        self.boot_entries = []     # El Torito: dicts platform/bootable/extent
        self._parse()

    # -- low level ------------------------------------------------------
    def _read_sectors(self, fh, sector, count=1):
        fh.seek(sector * SECTOR)
        return fh.read(count * SECTOR)

    def _parse(self):
        with open(self.path, "rb") as fh:
            pvd = None
            svd_joliet = None
            boot_record = None
            for sector in range(16, 64):
                data = self._read_sectors(fh, sector)
                if len(data) < SECTOR or data[1:6] != b"CD001":
                    if sector == 16:
                        raise FisixIsoError(
                            "%s is not an ISO9660 image (no CD001 at sector 16)"
                            % self.path)
                    break
                kind = data[0]
                if kind == 1 and pvd is None:
                    pvd = data
                elif kind == 2:
                    # Joliet escape sequences: %/@, %/C, %/E
                    esc = data[88:120]
                    if b"%/@" in esc or b"%/C" in esc or b"%/E" in esc:
                        svd_joliet = data
                elif kind == 0 and data[7:30].rstrip(b"\x00 ") == b"EL TORITO SPECIFICATION":
                    boot_record = data
                elif kind == 255:
                    break
            if pvd is None:
                raise FisixIsoError("%s: no primary volume descriptor" % self.path)
            self.volume_label = pvd[40:72].decode("ascii", "replace").strip()
            # Name source, in order: Rock Ridge NM entries on the
            # primary tree (what Linux installers actually read, and
            # the only tree guaranteed to carry long lowercase names
            # like fisix-install-bootloader.sh after a xorriso replay),
            # then Joliet, then plain ISO9660 8.3 normalization.
            root = pvd[156:190]
            if self._has_rock_ridge(fh, root):
                self._walk(fh, root, "", joliet=False, rock_ridge=True)
            elif svd_joliet is not None:
                self._walk(fh, svd_joliet[156:190], "", joliet=True)
            else:
                self._walk(fh, root, "", joliet=False)
            if boot_record is not None:
                catalog_sector = struct.unpack_from("<I", boot_record, 71)[0]
                self._parse_boot_catalog(fh, catalog_sector)

    def _system_use(self, fh, rec):
        """Yield (signature, payload) SUSP entries of a directory
        record, following CE continuation areas."""
        name_len = rec[32]
        pos = 33 + name_len + (0 if name_len % 2 else 1)
        areas = [rec[pos:]]
        seen = 0
        while areas and seen < 8:
            area = areas.pop(0)
            seen += 1
            i = 0
            while i + 4 <= len(area):
                sig = area[i:i + 2]
                length = area[i + 2]
                if length < 4 or i + length > len(area):
                    break
                payload = area[i + 4:i + length]
                if sig == b"CE" and len(payload) >= 24:
                    block = struct.unpack_from("<I", payload, 0)[0]
                    offset = struct.unpack_from("<I", payload, 8)[0]
                    size = struct.unpack_from("<I", payload, 16)[0]
                    fh.seek(block * SECTOR + offset)
                    areas.append(fh.read(size))
                else:
                    yield sig, payload
                i += length

    def _has_rock_ridge(self, fh, root_record):
        # The root "." record of the root directory carries SP/ER.
        extent = _both_endian_32(root_record, 2)
        data = self._read_sectors(fh, extent)
        if not data or data[0] < 34:
            return False
        for sig, payload in self._system_use(fh, data[:data[0]]):
            if sig == b"ER" and b"RRIP" in payload:
                return True
            if sig == b"SP":
                return True
        return False

    def _rr_name(self, fh, rec):
        parts = []
        for sig, payload in self._system_use(fh, rec):
            if sig == b"NM" and payload:
                flags = payload[0]
                if flags & 0x06:  # CURRENT / PARENT components
                    continue
                parts.append(payload[1:])
                if not (flags & 0x01):  # no CONTINUE
                    break
        if parts:
            return b"".join(parts).decode("utf-8", "replace")
        return None

    def _walk(self, fh, dir_record, prefix, joliet, rock_ridge=False):
        extent = _both_endian_32(dir_record, 2)
        size = _both_endian_32(dir_record, 10)
        data = self._read_sectors(fh, extent, (size + SECTOR - 1) // SECTOR)[:size]
        pos = 0
        while pos < len(data):
            rec_len = data[pos]
            if rec_len == 0:
                # Padding to the next sector boundary.
                pos = ((pos // SECTOR) + 1) * SECTOR
                continue
            rec = data[pos:pos + rec_len]
            if len(rec) < 34:
                break
            name_len = rec[32]
            raw_name = rec[33:33 + name_len]
            flags = rec[25]
            is_dir = bool(flags & 0x02)
            pos += rec_len
            if raw_name in (b"\x00", b"\x01"):
                continue
            if rock_ridge:
                name = self._rr_name(fh, rec)
                if name is None:
                    name = raw_name.decode("ascii", "replace")
                    if ";" in name:
                        name = name.split(";", 1)[0]
                    name = name.lower()
                    if name.endswith("."):
                        name = name[:-1]
            elif joliet:
                name = raw_name.decode("utf-16-be", "replace")
            else:
                name = raw_name.decode("ascii", "replace")
                if ";" in name:
                    name = name.split(";", 1)[0]
                name = name.lower()
                if name.endswith("."):
                    name = name[:-1]
            path = prefix + "/" + name
            entry = IsoEntry(path, _both_endian_32(rec, 2),
                             _both_endian_32(rec, 10), is_dir)
            self.entries[path.lower()] = entry
            if is_dir:
                self._walk(fh, rec, path, joliet, rock_ridge)

    def _parse_boot_catalog(self, fh, catalog_sector):
        data = self._read_sectors(fh, catalog_sector)
        if len(data) < 64:
            return
        # Validation entry: header 0x01, platform byte at offset 1.
        platform = data[1]
        off = 32
        while off + 32 <= len(data):
            entry = data[off:off + 32]
            header = entry[0]
            if header in (0x90, 0x91):  # section header (more / final)
                platform = entry[1]
                count = struct.unpack_from("<H", entry, 2)[0]
                off += 32
                for _ in range(count):
                    if off + 32 > len(data):
                        break
                    self._add_boot_entry(data[off:off + 32], platform)
                    off += 32
                if header == 0x91:
                    break
                continue
            if off == 32:  # initial/default entry
                self._add_boot_entry(entry, platform)
                off += 32
                continue
            break

    def _add_boot_entry(self, entry, platform):
        self.boot_entries.append({
            "platform": platform,          # 0x00 = BIOS x86, 0xEF = UEFI
            "bootable": entry[0] == 0x88,
            "extent": struct.unpack_from("<I", entry, 8)[0],
        })

    # -- accessors --------------------------------------------------------
    def has(self, path):
        return path.lower() in self.entries

    def paths(self):
        return sorted(e.path for e in self.entries.values())

    def read_file(self, path, limit=None):
        entry = self.entries.get(path.lower())
        if entry is None or entry.is_dir:
            raise FisixIsoError("file not in ISO: %s" % path)
        size = entry.size if limit is None else min(entry.size, limit)
        with open(self.path, "rb") as fh:
            fh.seek(entry.extent * SECTOR)
            return fh.read(size)

    def extract_file(self, path, dest):
        entry = self.entries.get(path.lower())
        if entry is None or entry.is_dir:
            raise FisixIsoError("file not in ISO: %s" % path)
        os.makedirs(os.path.dirname(os.path.abspath(dest)), exist_ok=True)
        remaining = entry.size
        with open(self.path, "rb") as src, open(dest, "wb") as dst:
            src.seek(entry.extent * SECTOR)
            while remaining > 0:
                chunk = src.read(min(1024 * 1024, remaining))
                if not chunk:
                    break
                dst.write(chunk)
                remaining -= len(chunk)

    def boot_platforms(self):
        return sorted({b["platform"] for b in self.boot_entries if b["bootable"]})


# --------------------------------------------------------------------------
# Distro detection
# --------------------------------------------------------------------------

class DistroInfo:
    def __init__(self, distro, version, arch, flavor, disk_info):
        self.distro = distro        # "debian" | "ubuntu"
        self.version = version      # e.g. "13.1", "24.04.3", may be ""
        self.arch = arch            # "amd64" | "arm64" | ""
        self.flavor = flavor        # "server" | "desktop" | "installer" | ""
        self.disk_info = disk_info

    def describe(self):
        bits = [self.distro]
        if self.version:
            bits.append(self.version)
        if self.flavor:
            bits.append(self.flavor)
        if self.arch:
            bits.append(self.arch)
        return " ".join(bits)


def detect_distro(paths, read_small):
    """paths: iterable of ISO paths. read_small(path)->bytes|None."""
    have = {p.lower() for p in paths}
    disk_info = ""
    raw = read_small("/.disk/info")
    if raw:
        disk_info = raw.decode("utf-8", "replace").strip()
    info_l = disk_info.lower()

    def arch_from(*needles):
        for text in needles:
            if "arm64" in text or "aarch64" in text:
                return "arm64"
            if "amd64" in text or "x86_64" in text:
                return "amd64"
        return ""

    is_debian = (
        "debian" in info_l
        or any(p.startswith("/install.amd/") or p.startswith("/install.arm64/")
               for p in have)
        or "/debian" in have
        or any("debian-installer" in p for p in have)
    )
    is_ubuntu = (
        "ubuntu" in info_l
        or ("/casper/vmlinuz" in have and "/.disk/info" in have)
    )
    if is_debian and not is_ubuntu:
        m = re.search(r"debian[^0-9]*([0-9]+(?:\.[0-9]+)*)", info_l)
        arch = arch_from(info_l, " ".join(sorted(have)))
        if not arch and "/install.amd/vmlinuz" in have:
            arch = "amd64"
        return DistroInfo("debian", m.group(1) if m else "", arch,
                          "installer", disk_info)
    if is_ubuntu:
        m = re.search(r"ubuntu[^0-9]*([0-9]+\.[0-9]+(?:\.[0-9]+)?)", info_l)
        arch = arch_from(info_l)
        # Server images carry the subiquity installer squashfs; desktop
        # images carry the live desktop squashfs + ubiquity/Flutter
        # installer and say so in .disk/info.
        server = ("server" in info_l
                  or "/casper/ubuntu-server-minimal.squashfs" in have
                  or "/casper/installer.squashfs" in have
                  or any("subiquity" in p for p in have))
        desktop = ("desktop" in info_l
                   or "/casper/filesystem.squashfs" in have and not server)
        flavor = "server" if server else ("desktop" if desktop else "")
        return DistroInfo("ubuntu", m.group(1) if m else "", arch,
                          flavor, disk_info)
    raise FisixIsoError(
        "unrecognized installer image: no Debian (debian-installer) or "
        "Ubuntu (casper/subiquity) layout found. Refusing to modify an "
        "unknown image.")


def check_supported(info):
    if info.arch and info.arch != "amd64":
        raise FisixIsoError(
            "%s %s images are not supported: the FisixOS bootloader is "
            "x86-64 UEFI (BOOTX64.EFI). Use the amd64 image."
            % (info.distro, info.arch))
    if info.distro == "ubuntu" and info.flavor == "desktop":
        raise FisixIsoError(
            "Ubuntu Desktop ISO detected. Desktop support is not "
            "verified (its installer does not offer the same autoinstall "
            "late-commands contract as Ubuntu Server), so this tool "
            "refuses it instead of producing a broken image. Use an "
            "Ubuntu Server ISO, or install normally and run "
            "fisix-install-bootloader.sh afterwards.")
    if info.distro == "ubuntu" and info.flavor != "server":
        raise FisixIsoError(
            "Ubuntu image detected but it does not look like Ubuntu "
            "Server (no subiquity installer found). Refusing; use an "
            "Ubuntu Server ISO.")


# --------------------------------------------------------------------------
# Payload generation: preseed, autoinstall seed, manifest
# --------------------------------------------------------------------------

def install_command(distro, first_boot, replace_grub):
    flags = "--distro %s --target /target --payload /cdrom/fisix" % distro
    if first_boot:
        flags += " --first-boot"
    flags += " --replace-grub" if replace_grub else " --keep-grub"
    return "sh /cdrom/fisix/fisix-install-bootloader.sh " + flags


def make_preseed(first_boot, replace_grub):
    # Keys verified against the Debian Installation Guide preseed
    # appendix: grub-installer/skip + lilo-installer/skip install no
    # bootloader at all; preseed/late_command runs with /target usable.
    return (
        "# FisixOS bootloader preseed - added by fisix-iso.\n"
        "# Only the bootloader choice is preseeded; every other installer\n"
        "# question is still asked normally. GRUB and LILO are skipped\n"
        "# entirely and the FisixOS bootloader is installed instead.\n"
        "d-i grub-installer/skip boolean true\n"
        "d-i lilo-installer/skip boolean true\n"
        "d-i preseed/late_command string \\\n"
        "    mkdir -p /target/root/fisix && \\\n"
        "    cp /cdrom/fisix/fisix-install-bootloader.sh /target/root/fisix/ && \\\n"
        "    " + install_command("debian", first_boot, replace_grub) + "\n"
    )


def make_user_data(first_boot, replace_grub):
    # interactive-sections ['*'] (documented in the Subiquity autoinstall
    # reference) asks every usual question; this file only adds
    # late-commands. There is no documented autoinstall key to skip
    # GRUB, so GRUB is installed by curtin and then displaced.
    cmd = install_command("ubuntu", first_boot, replace_grub)
    return (
        "#cloud-config\n"
        "# FisixOS bootloader autoinstall seed - added by fisix-iso.\n"
        "# interactive-sections ['*'] keeps the install fully interactive;\n"
        "# only late-commands are added. GRUB cannot be skipped in\n"
        "# Subiquity/curtin: it is installed, then displaced by the\n"
        "# FisixOS bootloader (kept as fallback unless --replace-grub).\n"
        "autoinstall:\n"
        "  version: 1\n"
        "  interactive-sections:\n"
        "    - '*'\n"
        "  late-commands:\n"
        "    - mkdir -p /target/root/fisix\n"
        "    - cp /cdrom/fisix/fisix-install-bootloader.sh /target/root/fisix/\n"
        "    - " + cmd + "\n"
    )


def make_meta_data():
    return "instance-id: fisix-iso\nlocal-hostname: ubuntu-server\n"


def kernel_args(distro, for_grub):
    if distro == "debian":
        return "preseed/file=/cdrom/fisix/preseed.cfg"
    # NoCloud seed inside the ISO. The 'autoinstall' kernel keyword is
    # deliberately omitted so Subiquity still asks for confirmation
    # before using the seed. GRUB needs the semicolon escaped.
    sep = "\\;" if for_grub else ";"
    return "ds=nocloud%ss=/cdrom/fisix/nocloud/" % sep


# --------------------------------------------------------------------------
# Boot menu injection. The normal entry is cloned, never edited: the
# original text stays byte-identical and the clone gets the new title
# plus the FisixOS kernel arguments.
# --------------------------------------------------------------------------

def _grub_menuentries(text):
    """Yield (start, end, title) for each top-level menuentry block."""
    results = []
    for m in re.finditer(r"(?m)^[ \t]*menuentry[ \t]+(['\"])(.*?)\1[^\{]*\{", text):
        depth = 1
        i = m.end()
        while i < len(text) and depth > 0:
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
            i += 1
        results.append((m.start(), i, m.group(2)))
    return results


def inject_grub_cfg(text, distro):
    label = MENU_LABEL[distro]
    if label in text:
        return text  # already injected; idempotent
    entries = _grub_menuentries(text)
    if not entries:
        raise FisixIsoError("grub.cfg has no menuentry to clone")
    # Clone the first real install entry (skip firmware/memtest entries).
    chosen = None
    for start, end, title in entries:
        block = text[start:end]
        if re.search(r"(?m)^[ \t]*linux[ \t]", block) and \
                not re.search(r"memtest|firmware|uefi", title, re.I):
            chosen = (start, end, title)
            break
    if chosen is None:
        raise FisixIsoError("grub.cfg has no linux install entry to clone")
    start, end, _title = chosen
    block = text[start:end]
    block = re.sub(r"(menuentry[ \t]+)(['\"]).*?\2",
                   lambda m: m.group(1) + m.group(2) + label + m.group(2),
                   block, count=1)
    args = kernel_args(distro, for_grub=True)
    def add_args(m):
        line = m.group(0)
        if " ---" in line:
            return line.replace(" ---", " " + args + " ---", 1)
        return line + " " + args
    block, n = re.subn(r"(?m)^[ \t]*linux[ \t]+.*$", add_args, block, count=1)
    if n == 0:
        raise FisixIsoError("cloned grub entry has no linux line")
    return text[:end] + "\n" + block + "\n" + text[end:]


def inject_isolinux_cfg(text, distro):
    label = MENU_LABEL[distro]
    if label in text:
        return text
    # Split into label blocks; clone the first with a kernel line.
    parts = re.split(r"(?m)(?=^label[ \t])", text)
    for idx, part in enumerate(parts):
        if not part.startswith("label"):
            continue
        if not re.search(r"(?m)^[ \t]*(kernel|linux)[ \t]", part):
            continue
        if re.search(r"(?mi)^[ \t]*menu label.*(memtest|firmware)", part):
            continue
        block = part.rstrip("\n")
        block = re.sub(r"(?m)^label[ \t]+\S+", "label fisix", block, count=1)
        if re.search(r"(?m)^[ \t]*menu label[ \t]", block):
            block = re.sub(r"(?m)^([ \t]*menu label[ \t]+).*$",
                           lambda m: m.group(1) + label, block, count=1)
        else:
            block = block.replace("label fisix",
                                  "label fisix\n\tmenu label " + label, 1)
        args = kernel_args(distro, for_grub=False)
        if re.search(r"(?m)^[ \t]*append[ \t]", block):
            def add_args(m):
                line = m.group(0)
                if " ---" in line:
                    return line.replace(" ---", " " + args + " ---", 1)
                return line + " " + args
            block = re.sub(r"(?m)^[ \t]*append[ \t]+.*$", add_args,
                           block, count=1)
        else:
            block += "\n\tappend " + args
        parts.insert(idx + 1, block + "\n")
        return "".join(parts)
    raise FisixIsoError("isolinux config has no kernel label to clone")


GRUB_CFG_CANDIDATES = ["/boot/grub/grub.cfg", "/boot/grub2/grub.cfg"]
ISOLINUX_CANDIDATES = [
    "/isolinux/txt.cfg", "/isolinux/isolinux.cfg", "/isolinux/menu.cfg",
    "/isolinux/syslinux.cfg", "/syslinux/txt.cfg", "/syslinux/syslinux.cfg",
]


# --------------------------------------------------------------------------
# Bootloader payload
# --------------------------------------------------------------------------

def find_bootloader(explicit):
    here = os.path.dirname(os.path.abspath(__file__))
    candidates = []
    if explicit:
        candidates.append(explicit)
    if os.environ.get("FISIX_BOOTLOADER"):
        candidates.append(os.environ["FISIX_BOOTLOADER"])
    candidates += [
        os.path.join(here, "payload", "BOOTX64.EFI"),
        os.path.join(here, "BOOTX64.EFI"),
        os.path.join(here, "MULTIBOOT.EFI"),
        # OSC/tools/fisix-iso -> OSC/EFI/BOOT/MULTIBOOT.EFI (make
        # multiboot-bootloader output)
        os.path.join(here, "..", "..", "EFI", "BOOT", "MULTIBOOT.EFI"),
        os.path.join(os.getcwd(), "BOOTX64.EFI"),
        os.path.join(os.getcwd(), "MULTIBOOT.EFI"),
    ]
    for cand in candidates:
        if cand and os.path.isfile(cand):
            return os.path.abspath(cand)
    raise FisixIsoError(
        "FisixOS multiboot bootloader binary not found. Build it with "
        "'make multiboot-bootloader' in OSC/ (produces "
        "EFI/BOOT/MULTIBOOT.EFI) or pass --bootloader <path>. The "
        "binary is never downloaded or bundled by this tool.")


def check_efi_binary(path):
    with open(path, "rb") as fh:
        head = fh.read(4096)
    if len(head) < 64 or head[0:2] != b"MZ":
        raise FisixIsoError("%s is not a PE/EFI binary (no MZ header)" % path)
    pe_off = struct.unpack_from("<I", head, 0x3C)[0]
    if pe_off + 6 > len(head) or head[pe_off:pe_off + 4] != b"PE\x00\x00":
        raise FisixIsoError("%s is not a PE/EFI binary (no PE signature)" % path)
    machine = struct.unpack_from("<H", head, pe_off + 4)[0]
    if machine != 0x8664:
        raise FisixIsoError(
            "%s is not x86-64 (machine 0x%04x); need BOOTX64.EFI" % (path, machine))


# --------------------------------------------------------------------------
# Repacking
# --------------------------------------------------------------------------

def find_tool(*names):
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    return None


REPACK_HELP = (
    "no ISO repacking tool found. Install one of:\n"
    "  - xorriso (preferred): on Windows install MSYS2 "
    "(https://www.msys2.org) then 'pacman -S xorriso', and run this "
    "tool from the MSYS2 shell or add C:\\msys64\\usr\\bin to PATH;\n"
    "  - oscdimg: part of the Windows ADK (Deployment Tools); add its "
    "folder to PATH.\n"
    "7-Zip alone can extract but cannot write a bootable ISO. This "
    "tool never downloads executables for you.")


def run(cmd):
    proc = subprocess.run(cmd, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True)
    if proc.returncode != 0:
        raise FisixIsoError("command failed (%d): %s\n%s"
                            % (proc.returncode, " ".join(cmd), proc.stdout[-4000:]))
    return proc.stdout


def repack_xorriso(xorriso, src_iso, out_iso, mappings):
    """mappings: list of (local_file, iso_path). Replay mode preserves
    El Torito BIOS+UEFI boot images, isohybrid GPT/MBR, Rock Ridge,
    Joliet and the volume label exactly; only mapped files change."""
    cmd = [xorriso, "-indev", src_iso, "-outdev", out_iso,
           "-boot_image", "any", "replay"]
    for local, iso_path in mappings:
        cmd += ["-map", local, iso_path]
    cmd += ["-commit"]
    run(cmd)


def repack_oscdimg(oscdimg, iso, info, out_iso, mappings, workdir):
    """Fallback: extract the whole tree and rebuild. Rock Ridge
    symlinks/permissions are lost on this path (Joliet names are kept);
    xorriso is strongly preferred."""
    tree = os.path.join(workdir, "tree")
    os.makedirs(tree)
    seven = find_tool("7z", "7zz", "7za")
    if seven:
        run([seven, "x", "-y", "-o" + tree, iso.path])
    else:
        for entry in iso.entries.values():
            if entry.is_dir:
                continue
            dest = os.path.join(tree, entry.path.lstrip("/"))
            iso.extract_file(entry.path, dest)
    for local, iso_path in mappings:
        dest = os.path.join(tree, iso_path.lstrip("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        shutil.copyfile(local, dest)
    # Locate boot images by El Torito extent -> path.
    by_extent = {e.extent: e.path for e in iso.entries.values() if not e.is_dir}
    bios = uefi = None
    for b in iso.boot_entries:
        if not b["bootable"]:
            continue
        p = by_extent.get(b["extent"])
        if p is None:
            continue
        local = os.path.join(tree, p.lstrip("/"))
        if b["platform"] == 0x00:
            bios = local
        elif b["platform"] == 0xEF:
            uefi = local
    if not bios and not uefi:
        raise FisixIsoError("input ISO has no El Torito boot image to preserve")
    bootdata = []
    if bios:
        bootdata.append("#p0,e,b%s" % bios)
    if uefi:
        bootdata.append("#pEF,e,b%s" % uefi)
    cmd = [oscdimg, "-m", "-o", "-u2", "-udfver102",
           "-l" + (iso.volume_label or "FISIX"),
           "-bootdata:%d%s" % (len(bootdata), "".join(bootdata)),
           tree, out_iso]
    run(cmd)


# --------------------------------------------------------------------------
# Modify / verify
# --------------------------------------------------------------------------

def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def build_mappings(iso, info, bootloader, first_boot, replace_grub,
                   payload_dir, workdir):
    """Stage every new/changed file under workdir; return mappings."""
    staged = os.path.join(workdir, "staged")
    mappings = []

    def stage(content_bytes, iso_path):
        local = os.path.join(staged, iso_path.lstrip("/"))
        os.makedirs(os.path.dirname(local), exist_ok=True)
        with open(local, "wb") as fh:
            fh.write(content_bytes)
        mappings.append((local, iso_path))

    def stage_file(src, iso_path):
        local = os.path.join(staged, iso_path.lstrip("/"))
        os.makedirs(os.path.dirname(local), exist_ok=True)
        shutil.copyfile(src, local)
        mappings.append((local, iso_path))

    stage_file(bootloader, "/fisix/BOOTX64.EFI")
    script = os.path.join(payload_dir, "fisix-install-bootloader.sh")
    if not os.path.isfile(script):
        raise FisixIsoError("payload script missing: %s" % script)
    stage_file(script, "/fisix/fisix-install-bootloader.sh")
    # Extra payload files (e.g. future microkernel server files) ride
    # along verbatim; the current microkernel is compiled into
    # BOOTX64.EFI, so normally there are none.
    if os.path.isdir(payload_dir):
        for name in sorted(os.listdir(payload_dir)):
            if name in ("fisix-install-bootloader.sh", "BOOTX64.EFI"):
                continue
            full = os.path.join(payload_dir, name)
            if os.path.isfile(full):
                stage_file(full, "/fisix/" + name)
    manifest = {
        "tool": "fisix-iso",
        "tool_version": TOOL_VERSION,
        "distro": info.distro,
        "distro_version": info.version,
        "arch": info.arch or "amd64",
        "first_boot": first_boot,
        "grub": ("skipped (debian-installer)" if info.distro == "debian"
                 else "installed then displaced"
                      + ("; ESP entry removed" if replace_grub
                         else "; kept as fallback")),
        "secure_boot": "FisixOS bootloader is unsigned; disable Secure "
                       "Boot or MOK-sign BOOTX64.EFI",
    }
    stage(json.dumps(manifest, indent=2).encode() + b"\n",
          "/fisix/fisix-iso.json")
    if info.distro == "debian":
        stage(make_preseed(first_boot, replace_grub).encode(),
              "/fisix/preseed.cfg")
    else:
        stage(make_user_data(first_boot, replace_grub).encode(),
              "/fisix/nocloud/user-data")
        stage(make_meta_data().encode(), "/fisix/nocloud/meta-data")

    menus = []
    for cand in GRUB_CFG_CANDIDATES:
        if iso.has(cand):
            text = iso.read_file(cand).decode("utf-8", "replace")
            stage(inject_grub_cfg(text, info.distro).encode(), cand)
            menus.append(cand)
            break
    for cand in ISOLINUX_CANDIDATES:
        if iso.has(cand):
            text = iso.read_file(cand).decode("utf-8", "replace")
            # txt.cfg may only include other files; require a label.
            if not re.search(r"(?m)^label[ \t]", text):
                continue
            stage(inject_isolinux_cfg(text, info.distro).encode(), cand)
            menus.append(cand)
            break
    if not menus:
        raise FisixIsoError(
            "no boot menu found (looked for grub.cfg and isolinux "
            "configs); refusing to produce an image without the "
            "FisixOS setup option")
    return mappings, menus


def verify_output(out_iso, info, input_iso):
    out = IsoImage(out_iso)
    problems = []
    for required in ("/fisix/BOOTX64.EFI",
                     "/fisix/fisix-install-bootloader.sh",
                     "/fisix/fisix-iso.json"):
        if not out.has(required):
            problems.append("missing %s" % required)
    if info.distro == "debian" and not out.has("/fisix/preseed.cfg"):
        problems.append("missing /fisix/preseed.cfg")
    if info.distro == "ubuntu" and not out.has("/fisix/nocloud/user-data"):
        problems.append("missing /fisix/nocloud/user-data")
    label = MENU_LABEL[info.distro]
    menu_ok = False
    for cand in GRUB_CFG_CANDIDATES + ISOLINUX_CANDIDATES:
        if out.has(cand) and label.encode() in out.read_file(cand):
            menu_ok = True
    if not menu_ok:
        problems.append("FisixOS menu entry not found in output menus")
    in_platforms = set(input_iso.boot_platforms())
    out_platforms = set(out.boot_platforms())
    if in_platforms and not in_platforms.issubset(out_platforms):
        problems.append("boot platforms lost: input %s output %s"
                        % (sorted(in_platforms), sorted(out_platforms)))
    if input_iso.volume_label and out.volume_label != input_iso.volume_label:
        problems.append("volume label changed: %r -> %r"
                        % (input_iso.volume_label, out.volume_label))
    if problems:
        raise FisixIsoError("output ISO verification failed: "
                            + "; ".join(problems))
    return out


def inspect_iso(path):
    iso = IsoImage(path)
    def read_small(p):
        return iso.read_file(p, limit=65536) if iso.has(p) else None
    info = detect_distro(iso.paths(), read_small)
    print("file:         %s" % path)
    print("volume label: %s" % (iso.volume_label or "(none)"))
    print("detected:     %s" % info.describe())
    if info.disk_info:
        print(".disk/info:   %s" % info.disk_info)
    platforms = iso.boot_platforms()
    names = {0x00: "BIOS", 0xEF: "UEFI"}
    print("boot entries: %s" % (", ".join(
        names.get(p, "0x%02x" % p) for p in platforms) or "none"))
    try:
        check_supported(info)
        print("supported:    yes")
    except FisixIsoError as exc:
        print("supported:    no - %s" % exc)
    return info


def modify_iso(args):
    src = os.path.abspath(args.iso)
    if not os.path.isfile(src):
        raise FisixIsoError("input ISO not found: %s" % src)
    out = os.path.abspath(args.output) if args.output else \
        re.sub(r"\.iso$", "", src, flags=re.I) + "-fisix.iso"
    if os.path.normcase(out) == os.path.normcase(src):
        raise FisixIsoError("output must differ from input; the input "
                            "ISO is never modified in place")
    if os.path.exists(out) and not args.force:
        raise FisixIsoError("output already exists: %s (use --force)" % out)

    iso = IsoImage(src)
    def read_small(p):
        return iso.read_file(p, limit=65536) if iso.has(p) else None
    info = detect_distro(iso.paths(), read_small)
    check_supported(info)
    bootloader = find_bootloader(args.bootloader)
    check_efi_binary(bootloader)
    here = os.path.dirname(os.path.abspath(__file__))
    payload_dir = os.path.join(here, "payload")

    print("input:        %s" % src)
    print("detected:     %s (volume label %r)"
          % (info.describe(), iso.volume_label))
    print("bootloader:   %s" % bootloader)
    print("WARNING: the FisixOS bootloader is unsigned and will not "
          "load under Secure Boot.\n"
          "         Disable Secure Boot or MOK-sign BOOTX64.EFI. "
          "The normal GRUB entry\n"
          "         stays in the menu untouched.")
    if info.distro == "ubuntu":
        print("note: Ubuntu/Subiquity cannot skip GRUB; it will be "
              "installed, then\n      displaced by the FisixOS "
              "bootloader (%s)."
              % ("GRUB ESP entry removed" if args.replace_grub
                 else "GRUB kept as fallback"))

    workdir = tempfile.mkdtemp(prefix="fisix-iso-")
    try:
        mappings, menus = build_mappings(
            iso, info, bootloader, args.first_boot, args.replace_grub,
            payload_dir, workdir)
        print("menus edited: %s" % ", ".join(menus))
        xorriso = find_tool("xorriso")
        oscdimg = find_tool("oscdimg", "oscdimg.exe")
        if xorriso:
            print("repacking with xorriso (replay: boot images, label "
                  "and layout preserved)")
            repack_xorriso(xorriso, src, out, mappings)
        elif oscdimg:
            print("repacking with oscdimg (rebuild; xorriso preferred)")
            repack_oscdimg(oscdimg, iso, info, out, mappings, workdir)
        else:
            raise FisixIsoError(REPACK_HELP)
    finally:
        shutil.rmtree(workdir, ignore_errors=True)

    verify_output(out, info, iso)
    print("output:       %s (verified: /fisix payload, menu entry, "
          "boot entries, label)" % out)
    print("sha256 input:  %s" % sha256_of(src))
    print("sha256 output: %s" % sha256_of(out))
    print("boot the output ISO and pick: %r" % MENU_LABEL[info.distro])
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="fisix-iso",
        description="Add a 'install with FisixOS bootloader instead "
                    "of GRUB' option to a Debian/Ubuntu Server ISO.")
    sub = parser.add_subparsers(dest="command", required=True)
    p_mod = sub.add_parser("modify", help="produce a modified ISO")
    p_mod.add_argument("iso")
    p_mod.add_argument("-o", "--output")
    p_mod.add_argument("--bootloader",
                       help="path to FisixOS multiboot BOOTX64.EFI "
                            "(default: search payload/, ./, "
                            "OSC/EFI/BOOT/MULTIBOOT.EFI)")
    p_mod.add_argument("--first-boot", action="store_true",
                       help="set FisixOS first in UEFI BootOrder "
                            "after install (existing entries kept)")
    grub = p_mod.add_mutually_exclusive_group()
    grub.add_argument("--keep-grub", action="store_true",
                      help="keep GRUB's entry as fallback (default; "
                           "Ubuntu only, Debian skips GRUB entirely)")
    grub.add_argument("--replace-grub", action="store_true",
                      help="remove GRUB's ESP entry/files after the "
                           "FisixOS bootloader is installed (Ubuntu)")
    p_mod.add_argument("--force", action="store_true",
                       help="overwrite the output ISO if it exists")
    p_ins = sub.add_parser("inspect", help="detect distro/support only")
    p_ins.add_argument("iso")
    args = parser.parse_args(argv)
    try:
        if args.command == "inspect":
            inspect_iso(os.path.abspath(args.iso))
            return 0
        return modify_iso(args)
    except FisixIsoError as exc:
        print("fisix-iso: error: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
