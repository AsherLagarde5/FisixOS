# GRUB module for FFS (read-only)

## Files

- `ffs.c` — the module, modelled on `grub-core/fs/minix.c`. Implements
  the GRUB `grub_fs` interface: probe (via `fs_dir` on `/`, as GRUB
  does — there is no separate mount hook), `fs_dir`, `fs_open`,
  `fs_read`, `fs_close`, `fs_label`, `fs_uuid`, `fs_mtime`. Block
  mapping covers direct + single + double indirect blocks; holes read
  as zeroes. Superblock checks are magic/version/geometry (CRC32 is
  deliberately not verified at mount, like every other GRUB fs module).
  The file is GPLv3+ so it can link into GRUB, like every other file
  in `grub-core/fs/` (the FFS format itself is GPLv2 in FisixOS).
- `ffs.mod` — the built module (x86_64-efi, 6,795 bytes), built here
  from GRUB master (git.savannah.gnu.org, 2026-11-10).

## Build (from GRUB source)

```
git clone https://git.savannah.gnu.org/git/grub.git
cp ffs.c grub/grub-core/fs/ffs.c
# register the module, after the minix entry in grub-core/Makefile.core.def:
#   module = {
#     name = ffs;
#     common = fs/ffs.c;
#   };
# and add grub-core/fs/ffs.c to libgrubmods_a_SOURCES in Makefile.util.am
# (needed so grub-fstest links it in; the .mod alone does not need this)
./bootstrap
mkdir build && cd build
../grub/configure --target=x86_64 --with-platform=efi --disable-werror
make ffs.mod
```

Notes from this run's build: GRUB's build needs `gawk` (mawk's
`asorti` is missing — `genmoddep.awk` fails with mawk), plus
autoconf/automake/bison/flex/gettext/autopoint. Pass `AWK=gawk` to
make if `mawk` is the default awk.

## Proof (grub-fstest, this run)

With the module linked into `grub-fstest`, an FFS image formatted by
`mkfs.ffs` and populated with `ffs/tests/populate_ffs.c`
(`/hello.txt`, `/boot/grub/grub.cfg`):

```
./grub-fstest /tmp/ffs-grub.img ls /
./grub-fstest /tmp/ffs-grub.img cat /hello.txt
./grub-fstest /tmp/ffs-grub.img ls /boot/grub/
./grub-fstest /tmp/ffs-grub.img cat /boot/grub/grub.cfg
```

Full output is in `ffs/tests/proof.log`. This proves GRUB's filesystem
code reads FFS volumes: directory listing and file reads work through
GRUB's own `grub_fs` path, including a nested directory.

## Status

- Module builds (`ffs.mod`) and reads real FFS images via
  `grub-fstest` — proven.
- **Not yet boot-tested**: loading `ffs.mod` from a real GRUB
  (`insmod ffs` + `ls (hd0,gptX)/`) on hardware or in QEMU still needs
  doing — no QEMU was available in this run. The `grub-fstest` proof
  exercises the exact same module code paths (probe/dir/open/read),
  so the remaining risk is boot-environment integration, not the
  filesystem logic.
