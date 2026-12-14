#!/usr/bin/env python3
"""FisixOS `build default`: ISO with the LBAE Linux-based environment.

Asher's design (2026-12-14): use Debian to literally make it kind
of like Linux. The installer installs a Linux-based environment
(Debian-derived) that uses the FisixOS tools and apps on top, with
an advanced command-line utility / full standard Linux CLI, proot,
native KDE Plasma as the default desktop, and working `apt install`.
`build default` builds the ISO with the default flags (see
default-flags.conf): LBAE on, KDE Plasma preinstalled, installer
option in the boot menu.

This script generates the Debian rootfs with debootstrap + apt
(never committed; build artifact only), layers the FisixOS tools
on top, packs a squashfs payload, and assembles the default ISO
around the normal FisixOS ESP (whose boot menu carries the
Installer option). SHA-256 of every output is reported.

Usage:
  build_default.py [--dry-run] [--rootfs-only] [--skip-rootfs]
                   [--set KEY=VALUE ...] [--out DIR]
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OSC = os.path.dirname(HERE)

# ---------------------------------------------------------------- flags

def load_flags(path=None, overrides=None):
    """Resolve default flags from default-flags.conf (+ overrides)."""
    path = path or os.path.join(HERE, "default-flags.conf")
    flags = {}
    with open(path) as fh:
        for line in fh:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            flags[key.strip()] = value.strip()
    for item in overrides or []:
        key, value = item.split("=", 1)
        flags[key.strip()] = value.strip()
    return flags


def flag_on(flags, key):
    return flags.get(key, "0") == "1"


# ------------------------------------------------------------- manifest

def load_packages(path=None):
    """Parse packages.txt into {section: [package, ...]}."""
    path = path or os.path.join(HERE, "packages.txt")
    sections, current = {}, None
    with open(path) as fh:
        for line in fh:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            if line.startswith("[") and line.endswith("]"):
                current = line[1:-1].strip()
                sections[current] = []
            elif current:
                sections[current].append(line)
    return sections


def selected_packages(flags, sections=None):
    """Package list for the resolved flags, order-stable, deduped."""
    sections = sections if sections is not None else load_packages()
    wanted = ["base"]
    if flag_on(flags, "LBAE_CLI"):
        wanted.append("cli")
    if flag_on(flags, "LBAE_APT"):
        wanted.append("apt")
    if flag_on(flags, "LBAE_PROOT"):
        wanted.append("proot")
    if flag_on(flags, "LBAE_PLASMA"):
        wanted.append("plasma")
    out = []
    for name in wanted:
        for pkg in sections.get(name, []):
            if pkg not in out:
                out.append(pkg)
    return out


# ------------------------------------------------- generated rootfs files

def apt_sources(flags):
    """deb822 apt sources for the installed environment."""
    suite = flags["DEBIAN_SUITE"]
    comps = flags["DEBIAN_COMPONENTS"].replace(",", " ")
    return (
        "# FisixOS LBAE: Debian repositories for `apt install`.\n"
        "# Packages keep their own Debian licenses/attribution.\n"
        "Types: deb\n"
        f"URIs: {flags['DEBIAN_MIRROR']}\n"
        f"Suites: {suite} {suite}-updates\n"
        f"Components: {comps}\n"
        "Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg\n"
        "\n"
        "Types: deb\n"
        f"URIs: {flags['DEBIAN_SECURITY']}\n"
        f"Suites: {suite}-security\n"
        f"Components: {comps}\n"
        "Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg\n"
    )


def plasma_session(flags):
    """Default desktop session definition (KDE Plasma, Wayland)."""
    return (
        "[Desktop Entry]\n"
        "Name=FisixOS (KDE Plasma)\n"
        "Comment=FisixOS LBAE default session: KDE Plasma on Wayland\n"
        "Exec=/usr/bin/startplasma-wayland\n"
        "TryExec=/usr/bin/startplasma-wayland\n"
        "Type=Application\n"
        "DesktopNames=KDE\n"
    )


def sddm_config(flags):
    return (
        "[General]\n"
        "DisplayServer=wayland\n"
        "\n"
        "[Autologin]\n"
        "User=fisix\n"
        "Session=fisixos-plasma\n"
    )


def fisix_proot_script():
    """`fisix-proot`: run a command in a proot sandbox of this rootfs."""
    return (
        "#!/bin/sh\n"
        "# fisix-proot -- run a command under proot (PRoot: ptrace-based\n"
        "# chroot/bind sandbox, no root needed). Examples:\n"
        "#   fisix-proot /bin/bash\n"
        "#   fisix-proot -r /path/to/rootfs /usr/bin/apt-get update\n"
        "# Extra proot options pass through before the command.\n"
        "exec proot -0 -b /dev -b /proc -b /sys \"$@\"\n"
    )


def fisix_info_script(flags):
    return (
        "#!/bin/sh\n"
        "# fisix-info -- what this environment is.\n"
        "echo \"FisixOS LBAE: Linux-based environment (Debian-derived)\"\n"
        "echo \"FisixOS tools/apps layered on top: /opt/fisixos\"\n"
        f"echo \"Debian suite: {flags['DEBIAN_SUITE']}  "
        "Desktop: KDE Plasma (default)\"\n"
        "echo \"Install packages with: sudo apt install <package>\"\n"
        "echo \"Sandbox a command with: fisix-proot <command>\"\n"
    )


def apt_layer_hook():
    """dpkg/apt hook: keep the FisixOS layer intact across apt runs."""
    return (
        "# FisixOS layer preservation: after any apt/dpkg operation,\n"
        "# re-assert the FisixOS session/profile files if a package\n"
        "# replaced them. The layer itself lives in /opt/fisixos and\n"
        "# /usr/local, which Debian packages do not own.\n"
        "DPkg::Post-Invoke { \"/usr/local/sbin/fisix-layer-repair\"; };\n"
    )


def layer_repair_script(flags):
    return (
        "#!/bin/sh\n"
        "# Re-assert FisixOS layer files after apt operations.\n"
        "set -e\n"
        "mkdir -p /usr/share/wayland-sessions /etc/sddm.conf.d\n"
        "if [ ! -f /usr/share/wayland-sessions/fisixos-plasma.desktop ]; then\n"
        "  cp /opt/fisixos/layer/fisixos-plasma.desktop "
        "/usr/share/wayland-sessions/ 2>/dev/null || true\n"
        "fi\n"
        "if [ ! -f /etc/sddm.conf.d/fisixos.conf ]; then\n"
        "  cp /opt/fisixos/layer/sddm-fisixos.conf "
        "/etc/sddm.conf.d/fisixos.conf 2>/dev/null || true\n"
        "fi\n"
        "exit 0\n"
    )


def profile_script():
    return (
        "# FisixOS LBAE shell profile (advanced command line).\n"
        "export PATH=\"/opt/fisixos/bin:/usr/local/bin:$PATH\"\n"
        "export FISIXOS_LBAE=1\n"
        "alias fisix-apt='sudo apt'\n"
    )


def installer_config(flags):
    """Installer-mode configuration shipped in the ISO payload."""
    return (
        "# FisixOS LBAE installer mode.\n"
        "# Installs the Debian-derived Linux-based environment with\n"
        "# the FisixOS tools/apps on top. Run install-lbae.sh from\n"
        "# the live environment; whole-disk and single-partition\n"
        "# modes mirror the phase-5 image installer safeguards.\n"
        f"SUITE={flags['DEBIAN_SUITE']}\n"
        "PAYLOAD=/lbae/filesystem.squashfs\n"
        "DESKTOP=kde-plasma\n"
        "DEFAULT_SESSION=fisixos-plasma\n"
        "WHOLE_DISK_CONFIRM=ERASE\n"
        "PARTITION_CONFIRM=ERASE-PARTITION\n"
        "BOOT_ENTRY_OPT_IN=1\n"
    )


def layer_files(flags):
    """Map of rootfs-relative path -> (content, mode) for the layer."""
    return {
        "etc/apt/sources.list.d/debian.sources": (apt_sources(flags), 0o644),
        "etc/apt/apt.conf.d/99fisixos-layer": (apt_layer_hook(), 0o644),
        "usr/share/wayland-sessions/fisixos-plasma.desktop":
            (plasma_session(flags), 0o644),
        "etc/sddm.conf.d/fisixos.conf": (sddm_config(flags), 0o644),
        "usr/local/bin/fisix-proot": (fisix_proot_script(), 0o755),
        "usr/local/bin/fisix-info": (fisix_info_script(flags), 0o755),
        "usr/local/sbin/fisix-layer-repair":
            (layer_repair_script(flags), 0o755),
        "etc/profile.d/fisixos.sh": (profile_script(), 0o644),
        "etc/fisixos-lbae.conf": (installer_config(flags), 0o644),
        # Pristine copies the repair hook restores from.
        "opt/fisixos/layer/fisixos-plasma.desktop":
            (plasma_session(flags), 0o644),
        "opt/fisixos/layer/sddm-fisixos.conf": (sddm_config(flags), 0o644),
        "opt/fisixos/README":
            ("FisixOS tools and apps live here, layered on top of the\n"
             "Debian-derived Linux-based environment (LBAE). Original-\n"
             "source FisixOS apps only. Debian packages keep their own\n"
             "licenses under /usr/share/doc/.\n", 0o644),
    }


def write_layer(rootfs, flags):
    # debootstrap leaves a duplicate sources.list; the deb822
    # debian.sources in the layer is the one apt should use.
    legacy = os.path.join(rootfs, "etc", "apt", "sources.list")
    if os.path.exists(legacy):
        os.remove(legacy)
    for rel, (content, mode) in layer_files(flags).items():
        dest = os.path.join(rootfs, rel)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, "w") as fh:
            fh.write(content)
        os.chmod(dest, mode)
    # Original-source FisixOS apps, when built locally. Binaries are
    # build artifacts: copied into the payload, never committed.
    apps_src = os.path.join(OSC, "builtin-tools", "compiled")
    apps_dst = os.path.join(rootfs, "opt", "fisixos", "apps")
    os.makedirs(apps_dst, exist_ok=True)
    if os.path.isdir(apps_src):
        for name in sorted(os.listdir(apps_src)):
            if name == "clipong.fse":  # original-source app (phase 5)
                shutil.copy2(os.path.join(apps_src, name),
                             os.path.join(apps_dst, name))


# ------------------------------------------------------------------ build

def run(cmd, **kw):
    shown = [c.split("@")[-1] if "Proxy=" in c and "@" in c else c
             for c in cmd]
    print("+", " ".join(shown), flush=True)
    subprocess.run(cmd, check=True, **kw)


def apt_cmd(rootfs, *args):
    """apt-get in the chroot; build-host proxy passed build-time only,
    never written into the rootfs."""
    opts = ["-o", "Acquire::Retries=5",
            "-o", "Acquire::Queue-Mode=access",
            "-o", "Acquire::http::Pipeline-Depth=0",
            "-o", "Acquire::https::Pipeline-Depth=0"]
    for scheme in ("https", "http"):
        proxy = os.environ.get(f"{scheme}_proxy") or \
            os.environ.get(f"{scheme.upper()}_PROXY")
        if proxy:
            opts += ["-o", f"Acquire::{scheme}::Proxy={proxy}"]
    return ["chroot", rootfs, "apt-get"] + opts + list(args)


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def build_rootfs(rootfs, flags, packages):
    if os.geteuid() != 0:
        sys.exit("build default: rootfs generation needs root "
                 "(debootstrap/chroot); re-run with sudo")
    suite, mirror = flags["DEBIAN_SUITE"], flags["DEBIAN_MIRROR"]
    comps = flags["DEBIAN_COMPONENTS"]
    if not os.path.exists(os.path.join(rootfs, "usr", "bin", "apt-get")):
        run(["debootstrap", f"--arch={flags['ARCH']}",
             f"--components={comps}", "--variant=minbase",
             suite, rootfs, mirror])
    # apt sources first so `apt install` works inside the chroot.
    write_layer(rootfs, flags)
    env = dict(os.environ, DEBIAN_FRONTEND="noninteractive")
    chroot = ["chroot", rootfs]
    # Download with the host apt (some sandboxes block chroot
    # networking/proxies), resolving against the rootfs dpkg status
    # and verifying with the rootfs Debian keyring; then install
    # inside the chroot with no network needed. The shipped apt
    # configuration is the normal Debian one either way.
    state = os.path.join(os.path.dirname(os.path.abspath(rootfs)),
                         "apt-state")
    os.makedirs(os.path.join(state, "lists", "partial"), exist_ok=True)
    host_sources = os.path.join(state, "debian.sources")
    with open(host_sources, "w") as fh:
        fh.write(apt_sources(flags).replace(
            "/usr/share/keyrings/debian-archive-keyring.gpg",
            os.path.join(os.path.abspath(rootfs),
                         "usr/share/keyrings/"
                         "debian-archive-keyring.gpg")))
    host_apt = ["apt-get",
                "-o", f"Dir::Etc::sourcelist={host_sources}",
                "-o", "Dir::Etc::sourceparts=/dev/null",
                "-o", f"Dir::State::lists={state}/lists",
                "-o", "Dir::State::status=" + os.path.join(
                    os.path.abspath(rootfs), "var/lib/dpkg/status"),
                "-o", "Dir::Cache::archives=" + os.path.join(
                    os.path.abspath(rootfs), "var/cache/apt/archives"),
                "-o", "Acquire::Retries=5"]
    run(host_apt + ["update"], env=env)
    run(host_apt + ["install", "-y", "--download-only",
                    "--no-install-recommends"] + packages, env=env)
    # Give the chroot apt the same package lists, stop maintainer
    # scripts starting services, and bind proc/dev/sys for dpkg.
    lists_dst = os.path.join(rootfs, "var/lib/apt/lists")
    os.makedirs(lists_dst, exist_ok=True)
    for name in os.listdir(os.path.join(state, "lists")):
        src = os.path.join(state, "lists", name)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(lists_dst, name))
    policy = os.path.join(rootfs, "usr/sbin/policy-rc.d")
    with open(policy, "w") as fh:
        fh.write("#!/bin/sh\nexit 101\n")
    os.chmod(policy, 0o755)
    mounted = []
    try:
        for what in ("proc", "dev", "sys"):
            target = os.path.join(rootfs, what)
            os.makedirs(target, exist_ok=True)
            if subprocess.run(["mount", "--bind", f"/{what}", target],
                              capture_output=True).returncode == 0:
                mounted.append(target)
        run(apt_cmd(rootfs, "install", "-y", "--no-download",
                    "--no-install-recommends", *packages), env=env)
    finally:
        for target in reversed(mounted):
            subprocess.run(["umount", target], capture_output=True)
        if os.path.exists(policy):
            os.remove(policy)
    # Live/installer user + hostname; layer re-asserted last so apt
    # package conffiles never win over the FisixOS defaults.
    run(chroot + ["sh", "-c",
                  "id fisix >/dev/null 2>&1 || "
                  "useradd -m -s /bin/bash -G sudo fisix; "
                  "echo fisixos > /etc/hostname; "
                  "systemctl enable sddm 2>/dev/null || true"], env=env)
    write_layer(rootfs, flags)
    run(apt_cmd(rootfs, "clean"), env=env)


def pack_payload(rootfs, payload_dir):
    os.makedirs(payload_dir, exist_ok=True)
    squash = os.path.join(payload_dir, "filesystem.squashfs")
    if os.path.exists(squash):
        os.remove(squash)
    run(["mksquashfs", rootfs, squash, "-comp", "xz",
         "-e", "proc", "-e", "sys", "-e", "dev", "-e", "run",
         "-e", "var/cache/apt/archives", "-noappend", "-quiet"])
    boot = os.path.join(rootfs, "boot")
    for name in sorted(os.listdir(boot)):
        if name.startswith(("vmlinuz-", "initrd.img-")):
            shutil.copy2(os.path.join(boot, name),
                         os.path.join(payload_dir, name))
    return squash


def assemble_iso(payload_dir, flags, out_iso):
    """Default ISO = FisixOS ESP (Installer in boot menu) + LBAE payload."""
    iso_dir = os.path.join(os.path.dirname(out_iso), "iso-default")
    if os.path.isdir(iso_dir):
        shutil.rmtree(iso_dir)
    os.makedirs(os.path.join(iso_dir, "EFI", "BOOT"))
    os.makedirs(os.path.join(iso_dir, "lbae"))
    efi = os.path.join(OSC, "EFI", "BOOT", "BOOTX64.EFI")
    # El Torito load size caps at 32768x512 = 16 MiB; a larger ESP
    # image gets load size 0 and UEFI refuses it. `make iso` builds
    # a 16 MiB ESP at iso/esp.img -- prefer that one.
    esp = os.path.join(OSC, "iso", "esp.img")
    if not os.path.exists(esp):
        esp = os.path.join(OSC, "esp.img")
    for src in (efi, esp):
        if not os.path.exists(src):
            sys.exit(f"build default: {src} missing; run `make iso` first")
    shutil.copy2(efi, os.path.join(iso_dir, "EFI", "BOOT", "BOOTX64.EFI"))
    shutil.copy2(esp, os.path.join(iso_dir, "esp.img"))
    kernel = os.path.join(OSC, "kernel.bin")
    if os.path.exists(kernel):
        shutil.copy2(kernel, os.path.join(iso_dir, "kernel.bin"))
    for name in sorted(os.listdir(payload_dir)):
        shutil.copy2(os.path.join(payload_dir, name),
                     os.path.join(iso_dir, "lbae", name))
    with open(os.path.join(iso_dir, "lbae", "installer.conf"), "w") as fh:
        fh.write(installer_config(flags))
    shutil.copy2(os.path.join(HERE, "install-lbae.sh"),
                 os.path.join(iso_dir, "lbae", "install-lbae.sh"))
    # -boot-load-size: without it xorriso writes load size 0 for a
    # large ESP image and UEFI firmware refuses the El Torito entry.
    run(["xorriso", "-as", "mkisofs", "-V", "FISIXOS-DEFAULT",
         "-R", "-J", "-e", "esp.img", "-no-emul-boot",
         "-boot-load-size", "32768",
         "-o", out_iso, iso_dir])
    return out_iso


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--dry-run", action="store_true",
                    help="resolve flags/packages and print the plan only")
    ap.add_argument("--rootfs-only", action="store_true")
    ap.add_argument("--skip-rootfs", action="store_true",
                    help="reuse an existing rootfs, repack + ISO only")
    ap.add_argument("--set", action="append", default=[],
                    metavar="KEY=VALUE")
    ap.add_argument("--out", default=os.path.join(OSC, "build-default"))
    args = ap.parse_args(argv)

    flags = load_flags(overrides=args.set)
    packages = selected_packages(flags)
    print("FisixOS build default -- resolved flags:")
    for key in sorted(flags):
        print(f"  {key}={flags[key]}")
    print(f"Packages ({len(packages)}): {' '.join(packages)}")
    if not flag_on(flags, "LBAE"):
        print("LBAE=0: plain FisixOS ISO, no Linux-based payload. "
              "Use `make iso`.")
        return 0
    if args.dry_run:
        print("Dry run: no rootfs/ISO generated.")
        return 0

    rootfs = os.path.join(args.out, "rootfs")
    payload = os.path.join(args.out, "payload")
    os.makedirs(args.out, exist_ok=True)
    if not args.skip_rootfs:
        build_rootfs(rootfs, flags, packages)
    squash = pack_payload(rootfs, payload)
    print(f"payload: {squash} sha256={sha256(squash)}")
    if args.rootfs_only:
        return 0
    out_iso = os.path.join(args.out, "FisixOS-default.iso")
    assemble_iso(payload, flags, out_iso)
    print(f"ISO: {out_iso} sha256={sha256(out_iso)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
