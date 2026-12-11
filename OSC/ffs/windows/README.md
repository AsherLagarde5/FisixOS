# Windows driver for FFS (WinFsp)

## Chosen path: WinFsp, not a kernel driver

A native Windows kernel filesystem driver needs the Windows Driver Kit,
kernel debugging, and an EV code-signing certificate to load on a normal
machine. WinFsp (https://winfsp.dev, GPLv3) is the established user-mode
route — the same one sshfs-win and rclone use. `ffs_winfsp.c` implements
the WinFsp file-system interface on top of the shared FFS reference core
(`kernel/drivers/ffs_core.c`): open/read/write/create/mkdir/delete/
rename (files only)/truncate/readdir/getattr, with the whole image held
in memory and written back after every mutating operation.

## Build (on Windows)

1. Install Visual Studio (Desktop development with C++) and the WinFsp
   SDK + runtime from https://winfsp.dev/ (install the developer
   package; it drops headers under `C:\Program Files (x86)\WinFsp\inc`
   and import libraries under `...\lib`).
2. Copy `ffs_winfsp.c` and `kernel/drivers/ffs_core.c` /
   `kernel/drivers/ffs_core.h` into a project (or build from the
   FisixOS tree), and compile, e.g. with the VS Developer Command
   Prompt:

```
cl /O2 /W3 /I"%ProgramFiles(x86)%\WinFsp\inc" /I"path\to\ffs_core"
   ffs_winfsp.c ffs_core.c
   "%ProgramFiles(x86)%\WinFsp\lib\winfsp-x64.lib"
   /Fe:ffs_winfsp.exe
```

3. Format an image on any machine (`tools/mkfs.ffs`), copy it to the
   Windows machine, and mount it:

```
ffs_winfsp.exe C:\ffs\data.ffs X:
```

   The volume appears as drive `X:` in Explorer. Stop the process
   (Ctrl+C) to unmount; it flushes the image on exit.

## Status

- Source written and reviewed against the WinFsp file-system interface
  (memfs sample shape: `FspFileSystemCreate` with
  `FSP_FSCTL_VOLUME_PREFIX`, dispatcher, mount point).
- **Not built or tested**: there is no Windows machine in this run.
  The WinFsp calls used are the standard documented ones, and the
  FFS logic is the same core proven by the host tests and the Linux
  FUSE driver, but the driver must be compiled on Windows and mounted
  before it is claimed working. Known v1 limits: rename works for
  files only (directories cannot be renamed — see `ffs_rename` in the
  core); no symlinks, ACLs, or alternate data streams; timestamps are
  stored as Unix seconds; file sizes are capped at 4 GiB by the
  format.
