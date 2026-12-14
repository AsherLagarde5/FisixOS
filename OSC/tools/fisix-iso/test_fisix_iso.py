#!/usr/bin/env python3
"""Host tests for fisix_iso.py and payload/fisix-install-bootloader.sh.

Synthetic fixture trees only; no real Debian/Ubuntu ISO is needed.
If xorriso is present, a synthetic bootable mini-ISO is built and the
full modify+verify path runs against it. Run: python3 test_fisix_iso.py
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fisix_iso as fx  # noqa: E402

PASS = 0
FAIL = 0


def check(name, cond, extra=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("ok   %s" % name)
    else:
        FAIL += 1
        print("FAIL %s %s" % (name, extra))


def expect_error(name, fn, needle):
    try:
        fn()
    except fx.FisixIsoError as exc:
        check(name, needle in str(exc), "got: %s" % exc)
    else:
        check(name, False, "no error raised")


# --- detection -------------------------------------------------------------
DEBIAN_PATHS = ["/.disk/info", "/install.amd/vmlinuz", "/install.amd/initrd.gz",
                "/isolinux/isolinux.bin", "/isolinux/txt.cfg",
                "/boot/grub/grub.cfg", "/boot/grub/efi.img", "/pool/main"]
UBUNTU_SERVER_PATHS = ["/.disk/info", "/casper/vmlinuz", "/casper/initrd",
                       "/casper/ubuntu-server-minimal.squashfs",
                       "/boot/grub/grub.cfg", "/boot/grub/efi.img"]
UBUNTU_DESKTOP_PATHS = ["/.disk/info", "/casper/vmlinuz",
                        "/casper/filesystem.squashfs", "/boot/grub/grub.cfg"]


def reader(info):
    return lambda p: info.encode() if p == "/.disk/info" else None


info = fx.detect_distro(DEBIAN_PATHS, reader("Debian GNU/Linux 13.1.0 _Trixie_ - Official amd64 NETINST"))
check("detect debian", info.distro == "debian" and info.version == "13.1.0"
      and info.arch == "amd64", info.describe())
info = fx.detect_distro(UBUNTU_SERVER_PATHS, reader("Ubuntu-Server 24.04.3 LTS amd64"))
check("detect ubuntu server", info.distro == "ubuntu" and info.flavor == "server"
      and info.version == "24.04.3", info.describe())
fx.check_supported(info)
check("ubuntu server supported", True)
info = fx.detect_distro(UBUNTU_DESKTOP_PATHS, reader("Ubuntu 24.04.3 LTS amd64"))
check("detect ubuntu desktop", info.flavor == "desktop", info.describe())
expect_error("desktop refused with explanation",
             lambda: fx.check_supported(info), "Desktop")
info = fx.detect_distro(DEBIAN_PATHS, reader("Debian GNU/Linux 13.1 arm64"))
expect_error("arm64 refused", lambda: fx.check_supported(info), "amd64")
expect_error("unknown image refused",
             lambda: fx.detect_distro(["/readme.txt"], reader("")),
             "unrecognized")

# --- preseed / autoinstall generation (exact keys) --------------------------
pre = fx.make_preseed(first_boot=True, replace_grub=False)
check("preseed grub skip", "d-i grub-installer/skip boolean true" in pre)
check("preseed lilo skip", "d-i lilo-installer/skip boolean true" in pre)
check("preseed late_command", "d-i preseed/late_command string" in pre
      and "fisix-install-bootloader.sh" in pre and "--first-boot" in pre
      and "--keep-grub" in pre)
ud = fx.make_user_data(first_boot=False, replace_grub=True)
check("user-data cloud-config", ud.startswith("#cloud-config\n"))
check("user-data version", "  version: 1" in ud)
check("user-data interactive all", "interactive-sections:" in ud and "'*'" in ud)
check("user-data late-commands", "late-commands:" in ud
      and "fisix-install-bootloader.sh" in ud and "--replace-grub" in ud)
check("user-data no fake grub skip", "grub" not in ud.split("late-commands")[0]
      or "cannot be skipped" in ud)
check("meta-data", "instance-id:" in fx.make_meta_data())
check("debian kernel args", fx.kernel_args("debian", True)
      == "preseed/file=/cdrom/fisix/preseed.cfg")
check("ubuntu grub args escaped", fx.kernel_args("ubuntu", True)
      == r"ds=nocloud\;s=/cdrom/fisix/nocloud/")
check("ubuntu isolinux args", fx.kernel_args("ubuntu", False)
      == "ds=nocloud;s=/cdrom/fisix/nocloud/")

# --- menu injection -----------------------------------------------------------
GRUB = """set timeout=5
menuentry 'Install Debian' {
    linux /install.amd/vmlinuz vga=788 --- quiet
    initrd /install.amd/initrd.gz
}
menuentry 'UEFI Firmware Settings' {
    fwsetup
}
"""
out = fx.inject_grub_cfg(GRUB, "debian")
check("grub original untouched", GRUB.split("menuentry 'UEFI")[0] in out)
check("grub fisix entry added", fx.MENU_LABEL["debian"] in out)
check("grub preseed arg before ---",
      "preseed/file=/cdrom/fisix/preseed.cfg --- quiet" in out)
check("grub injection idempotent", fx.inject_grub_cfg(out, "debian") == out)

GRUB_U = """menuentry "Try or Install Ubuntu Server" {
    linux /casper/vmlinuz quiet ---
    initrd /casper/initrd
}
"""
out = fx.inject_grub_cfg(GRUB_U, "ubuntu")
check("ubuntu grub entry", fx.MENU_LABEL["ubuntu"] in out
      and r"ds=nocloud\;s=/cdrom/fisix/nocloud/" in out)

ISO_CFG = """label install
\tmenu label ^Install
\tkernel /install.amd/vmlinuz
\tappend vga=788 initrd=/install.amd/initrd.gz --- quiet
label memtest
\tmenu label Memory test
\tkernel /isolinux/memtest.bin
"""
out = fx.inject_isolinux_cfg(ISO_CFG, "debian")
check("isolinux original kept", "label install" in out and "label memtest" in out)
check("isolinux fisix label", "label fisix" in out
      and fx.MENU_LABEL["debian"] in out
      and "preseed/file=/cdrom/fisix/preseed.cfg --- quiet" in out)
check("isolinux idempotent", fx.inject_isolinux_cfg(out, "debian") == out)
expect_error("grub without linux entry refused",
             lambda: fx.inject_grub_cfg("menuentry 'x' { fwsetup }", "debian"),
             "no linux")

# --- EFI binary check ---------------------------------------------------------
tmp = tempfile.mkdtemp(prefix="fisix-iso-test-")
fake_efi = os.path.join(tmp, "BOOTX64.EFI")
blob = bytearray(512)
blob[0:2] = b"MZ"
struct.pack_into("<I", blob, 0x3C, 128)
blob[128:132] = b"PE\x00\x00"
struct.pack_into("<H", blob, 132, 0x8664)
open(fake_efi, "wb").write(blob)
fx.check_efi_binary(fake_efi)
check("fake x86-64 EFI accepted", True)
bad = os.path.join(tmp, "bad.efi")
open(bad, "wb").write(b"not a binary")
expect_error("non-PE refused", lambda: fx.check_efi_binary(bad), "MZ")

# --- install script: static checks + dry-run on fake target/ESP ---------------
script = os.path.join(HERE, "payload", "fisix-install-bootloader.sh")
text = open(script).read()
check("script set -eu", "set -eu" in text)
check("script logs", "/var/log/fisix-bootloader.log" in text)
check("script secure boot warning", "Secure Boot is ENABLED" in text)
check("script zz hook", "zz-fisix-bootloader" in text)
sh = shutil.which("sh")
check("sh syntax", subprocess.run([sh, "-n", script]).returncode == 0)

target = os.path.join(tmp, "target")
esp = os.path.join(tmp, "esp")
payload = os.path.join(tmp, "payload")
for d in ("boot", "etc/kernel/postinst.d", "var/log"):
    os.makedirs(os.path.join(target, d))
os.makedirs(esp)
os.makedirs(payload)
shutil.copyfile(fake_efi, os.path.join(payload, "BOOTX64.EFI"))
open(os.path.join(target, "etc/os-release"), "w").write('ID=ubuntu\n')
open(os.path.join(target, "etc/fstab"), "w").write(
    "UUID=root-uuid / ext4 defaults 0 1\nUUID=esp-uuid /boot/efi vfat umask=0077 0 1\n")
for ver in ("6.8.0-31-generic", "6.8.0-45-generic"):
    open(os.path.join(target, "boot/vmlinuz-" + ver), "w").write("kernel " + ver)
    open(os.path.join(target, "boot/initrd.img-" + ver), "w").write("initrd " + ver)
# Existing GRUB fallback files must survive --keep-grub.
os.makedirs(os.path.join(esp, "EFI/ubuntu"))
open(os.path.join(esp, "EFI/ubuntu/shimx64.efi"), "w").write("shim")

cmd = [sh, script, "--target", target, "--esp", esp, "--payload", payload,
       "--distro", "ubuntu", "--first-boot", "--keep-grub", "--dry-run"]
r1 = subprocess.run(cmd, capture_output=True, text=True)
check("install script dry-run 1", r1.returncode == 0, r1.stdout + r1.stderr)
check("ESP bootloader installed",
      os.path.isfile(os.path.join(esp, "EFI/FisixOS/BOOTX64.EFI")))
check("newest kernel copied",
      open(os.path.join(esp, "EFI/Ubuntu/vmlinuz.efi")).read()
      == "kernel 6.8.0-45-generic")
check("initrd copied", os.path.isfile(os.path.join(esp, "EFI/Ubuntu/initrd.img")))
bls = open(os.path.join(esp, "loader/entries/fisix-ubuntu.conf")).read()
check("BLS entry", "linux /EFI/Ubuntu/vmlinuz.efi" in bls
      and "options root=UUID=root-uuid ro" in bls, bls)
hook = os.path.join(target, "etc/kernel/postinst.d/zz-fisix-bootloader")
check("kernel hook installed+exec", os.path.isfile(hook) and os.access(hook, os.X_OK))
check("hook syntax", subprocess.run([sh, "-n", hook]).returncode == 0)
check("GRUB fallback kept", os.path.isfile(os.path.join(esp, "EFI/ubuntu/shimx64.efi")))
snapshot = {}
for root, _dirs, files in os.walk(esp):
    for f in files:
        p = os.path.join(root, f)
        snapshot[os.path.relpath(p, esp)] = open(p, "rb").read()
r2 = subprocess.run(cmd, capture_output=True, text=True)
check("install script dry-run 2 (idempotent)", r2.returncode == 0,
      r2.stdout + r2.stderr)
snapshot2 = {}
for root, _dirs, files in os.walk(esp):
    for f in files:
        p = os.path.join(root, f)
        snapshot2[os.path.relpath(p, esp)] = open(p, "rb").read()
check("second run identical ESP", snapshot == snapshot2)
# --replace-grub removes GRUB ESP files only.
cmd_r = [sh, script, "--target", target, "--esp", esp, "--payload", payload,
         "--distro", "ubuntu", "--replace-grub", "--dry-run"]
r3 = subprocess.run(cmd_r, capture_output=True, text=True)
check("replace-grub removes shim", r3.returncode == 0
      and not os.path.exists(os.path.join(esp, "EFI/ubuntu/shimx64.efi"))
      and os.path.isfile(os.path.join(esp, "EFI/FisixOS/BOOTX64.EFI")))

# --- xorriso command construction (mocked run) --------------------------------
captured = []
orig_run = fx.run
fx.run = lambda cmd: captured.append(cmd) or ""
fx.repack_xorriso("/usr/bin/xorriso", "in.iso", "out.iso",
                  [("/tmp/a", "/fisix/preseed.cfg")])
fx.run = orig_run
check("xorriso replay command", captured and "replay" in captured[0]
      and "-map" in captured[0] and "/fisix/preseed.cfg" in captured[0],
      str(captured))

# --- full modify on a synthetic bootable ISO (xorriso if present) -------------
xorriso = shutil.which("xorriso")
if xorriso:
    tree = os.path.join(tmp, "mini-debian")
    for d in (".disk", "install.amd", "isolinux", "boot/grub"):
        os.makedirs(os.path.join(tree, d))
    open(os.path.join(tree, ".disk/info"), "w").write(
        "Debian GNU/Linux 13.1.0 _Trixie_ - Official amd64 NETINST\n")
    open(os.path.join(tree, "install.amd/vmlinuz"), "wb").write(b"kernel")
    open(os.path.join(tree, "install.amd/initrd.gz"), "wb").write(b"initrd")
    open(os.path.join(tree, "isolinux/txt.cfg"), "w").write(ISO_CFG)
    open(os.path.join(tree, "isolinux/isolinux.bin"), "wb").write(b"\x00" * 2048)
    open(os.path.join(tree, "boot/grub/grub.cfg"), "w").write(GRUB)
    # Minimal FAT12 EFI boot image (xorriso only needs a file to embed).
    open(os.path.join(tree, "boot/grub/efi.img"), "wb").write(b"\x00" * 1474560)
    src_iso = os.path.join(tmp, "debian-mini.iso")
    subprocess.run([xorriso, "-as", "mkisofs", "-r", "-J", "-joliet-long",
                    "-V", "Debian 13.1 amd64",
                    "-b", "isolinux/isolinux.bin", "-c", "isolinux/boot.cat",
                    "-no-emul-boot", "-boot-load-size", "4",
                    "-boot-info-table",
                    "-eltorito-alt-boot", "-e", "boot/grub/efi.img",
                    "-no-emul-boot", "-o", src_iso, tree],
                   check=True, capture_output=True, text=True)
    iso = fx.IsoImage(src_iso)
    check("synthetic ISO label", iso.volume_label.startswith("Debian 13.1"),
          iso.volume_label)
    check("synthetic ISO BIOS+UEFI boot", set(iso.boot_platforms()) == {0x00, 0xEF},
          str(iso.boot_platforms()))
    out_iso = os.path.join(tmp, "debian-mini-fisix.iso")
    rc = fx.main(["modify", src_iso, "-o", out_iso,
                  "--bootloader", fake_efi, "--first-boot"])
    check("modify synthetic ISO", rc == 0 and os.path.isfile(out_iso))
    out = fx.IsoImage(out_iso)
    check("output payload", out.has("/fisix/BOOTX64.EFI")
          and out.has("/fisix/preseed.cfg")
          and out.has("/fisix/fisix-install-bootloader.sh"))
    check("output menu entry",
          fx.MENU_LABEL["debian"].encode() in out.read_file("/boot/grub/grub.cfg")
          and fx.MENU_LABEL["debian"].encode() in out.read_file("/isolinux/txt.cfg"))
    check("output boot preserved", set(out.boot_platforms()) == {0x00, 0xEF})
    check("output label preserved", out.volume_label == iso.volume_label)
    check("input untouched", not fx.IsoImage(src_iso).has("/fisix/preseed.cfg"))
    rc = fx.main(["modify", src_iso, "-o", src_iso, "--bootloader", fake_efi])
    check("in-place refused", rc == 1)
    # Ubuntu Server synthetic: grub.cfg only, NoCloud seed injected.
    utree = os.path.join(tmp, "mini-ubuntu")
    for d in (".disk", "casper", "boot/grub"):
        os.makedirs(os.path.join(utree, d))
    open(os.path.join(utree, ".disk/info"), "w").write(
        "Ubuntu-Server 24.04.3 LTS amd64\n")
    open(os.path.join(utree, "casper/vmlinuz"), "wb").write(b"kernel")
    open(os.path.join(utree, "casper/initrd"), "wb").write(b"initrd")
    open(os.path.join(utree, "casper/ubuntu-server-minimal.squashfs"),
         "wb").write(b"squashfs")
    open(os.path.join(utree, "boot/grub/grub.cfg"), "w").write(GRUB_U)
    open(os.path.join(utree, "boot/grub/efi.img"), "wb").write(b"\x00" * 1474560)
    usrc = os.path.join(tmp, "ubuntu-mini.iso")
    subprocess.run([xorriso, "-as", "mkisofs", "-r", "-J", "-joliet-long",
                    "-V", "Ubuntu-Server 24.04.3 amd64",
                    "-eltorito-alt-boot", "-e", "boot/grub/efi.img",
                    "-no-emul-boot", "-o", usrc, utree],
                   check=True, capture_output=True, text=True)
    uout = os.path.join(tmp, "ubuntu-mini-fisix.iso")
    rc = fx.main(["modify", usrc, "-o", uout, "--bootloader", fake_efi])
    check("modify synthetic ubuntu ISO", rc == 0 and os.path.isfile(uout))
    uiso = fx.IsoImage(uout)
    check("ubuntu nocloud seed", uiso.has("/fisix/nocloud/user-data")
          and uiso.has("/fisix/nocloud/meta-data")
          and b"interactive-sections" in uiso.read_file("/fisix/nocloud/user-data"))
    check("ubuntu menu entry",
          fx.MENU_LABEL["ubuntu"].encode() in uiso.read_file("/boot/grub/grub.cfg"))
    check("inspect command", fx.main(["inspect", usrc]) == 0)
else:
    print("skip synthetic ISO test (xorriso not present)")

shutil.rmtree(tmp, ignore_errors=True)
print("\n%d passed, %d failed" % (PASS, FAIL))
sys.exit(1 if FAIL else 0)
