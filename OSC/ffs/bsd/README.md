# BSD driver for FFS (FUSE)

`ffs_fuse_bsd.c` is the FreeBSD build of the same FUSE driver as
`ffs/linux/ffs_fuse.c`: it includes that file (same operation functions,
same shared core, same `--selftest` mode) and only changes the build.
This keeps the two drivers from drifting apart — a bug fixed in one is
fixed in the other.

## Build (FreeBSD 13/14)

```
pkg install fusefs-libs3
cc -O2 -Wall -Wextra -D_FILE_OFFSET_BITS=64 \
   -I../../kernel/drivers ffs_fuse_bsd.c ../../kernel/drivers/ffs_core.c \
   -o ffs_fuse_bsd -lfuse3 -lpthread
kldload fusefs          # once, as root
./ffs_fuse_bsd <image.ffs> <mountpoint>
umount <mountpoint>
```

Self-test without a kernel mount (exercises the same operations a
mount would call):

```
./ffs_fuse_bsd --selftest <image.ffs>
```

## Status

Not built or tested on BSD in this run — there is no BSD machine or VM
here. The Linux driver it includes is proven (builds, self-test passes,
real mount blocked only by this VM having no `/dev/fuse`); the BSD risk
is limited to build differences (header paths, libfuse3 port version).
