#!/usr/bin/env python3
"""Host tests for LBAE build default (phase 8).

Covers default-flags resolution, package/rootfs manifest
generation, installer-mode configuration, FisixOS-tools layering,
and apt sources / proot / Plasma session config generation.
Run: python3 tools/test_lbae_build_default.py
"""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "lbae"))
import build_default as bd

FAILURES = []


def check(name, cond):
    print(("PASS " if cond else "FAIL ") + name)
    if not cond:
        FAILURES.append(name)


flags = bd.load_flags()
check("default flags: LBAE on", bd.flag_on(flags, "LBAE"))
check("default flags: Plasma on", bd.flag_on(flags, "LBAE_PLASMA"))
check("default flags: installer on", bd.flag_on(flags, "LBAE_INSTALLER"))
check("default flags: proot on", bd.flag_on(flags, "LBAE_PROOT"))
check("default flags: CLI on", bd.flag_on(flags, "LBAE_CLI"))
check("default flags: apt on", bd.flag_on(flags, "LBAE_APT"))
check("default flags: Debian suite set", bool(flags.get("DEBIAN_SUITE")))

override = bd.load_flags(overrides=["LBAE_PLASMA=0"])
check("override: Plasma off resolves", not bd.flag_on(override, "LBAE_PLASMA"))
check("override: other defaults kept", bd.flag_on(override, "LBAE"))

pkgs = bd.selected_packages(flags)
for want in ("bash", "coreutils", "apt", "proot", "kde-plasma-desktop",
             "plasma-workspace", "kwin-wayland", "sddm",
             "linux-image-amd64", "systemd-sysv"):
    check(f"manifest includes {want}", want in pkgs)
check("manifest deduped", len(pkgs) == len(set(pkgs)))
no_plasma = bd.selected_packages(override)
check("manifest without Plasma drops kde-plasma-desktop",
      "kde-plasma-desktop" not in no_plasma)
check("manifest without Plasma keeps proot/apt",
      "proot" in no_plasma and "apt" in no_plasma)

sources = bd.apt_sources(flags)
check("apt sources: mirror", flags["DEBIAN_MIRROR"] in sources)
check("apt sources: suite + updates + security",
      flags["DEBIAN_SUITE"] in sources and "-security" in sources)
check("apt sources: signed-by keyring", "Signed-By:" in sources)

session = bd.plasma_session(flags)
check("plasma session: startplasma-wayland",
      "Exec=/usr/bin/startplasma-wayland" in session)
check("sddm defaults to Plasma session",
      "Session=fisixos-plasma" in bd.sddm_config(flags))
check("proot wrapper execs proot", "exec proot" in bd.fisix_proot_script())
check("apt hook preserves layer",
      "fisix-layer-repair" in bd.apt_layer_hook())
check("profile puts FisixOS tools on PATH",
      "/opt/fisixos/bin" in bd.profile_script())

conf = bd.installer_config(flags)
check("installer config: payload path", "filesystem.squashfs" in conf)
check("installer config: Plasma desktop", "DESKTOP=kde-plasma" in conf)
check("installer config: erase confirms",
      "ERASE" in conf and "ERASE-PARTITION" in conf)

with tempfile.TemporaryDirectory() as rootfs:
    bd.write_layer(rootfs, flags)
    for rel in bd.layer_files(flags):
        check(f"layer writes {rel}",
              os.path.exists(os.path.join(rootfs, rel)))
    check("layer: fisix-proot executable",
          os.access(os.path.join(rootfs, "usr/local/bin/fisix-proot"),
                    os.X_OK))
    check("layer: apps dir exists",
          os.path.isdir(os.path.join(rootfs, "opt/fisixos/apps")))

installer = os.path.join(os.path.dirname(__file__), "..", "lbae",
                         "install-lbae.sh")
for mode, confirm in (("--disk", "ERASE"), ("--partition", "ERASE-PARTITION")):
    out = subprocess.run(["sh", installer, "--dry-run", mode, "/dev/sdz"],
                         capture_output=True, text=True)
    check(f"installer dry-run {mode} ok", out.returncode == 0)
    check(f"installer dry-run {mode} unpacks payload",
          "unsquashfs" in out.stdout)

print(f"\n{len(FAILURES)} failure(s)")
sys.exit(1 if FAILURES else 0)
