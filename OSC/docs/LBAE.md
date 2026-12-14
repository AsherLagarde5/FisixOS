# LBAE — Linux Based Advanced Environment

LBAE is an optional FisixOS build environment for running
Debian packages, with **KDE Plasma as the default desktop
session**. This document describes the foundation build: what
exists, what does not, and the exact blockers between here and
a running Plasma desktop. Read it before claiming anything
about Plasma on FisixOS.

## Build option

```sh
make -C OSC kernel              # base build (default, LBAE off)
make -C OSC kernel FISIX_LBAE=1 # LBAE build
```

`FISIX_LBAE` follows the existing `FISIX_NO_*` Makefile option
pattern in `OSC/Makefile`, default off. With LBAE off,
`kernel/drivers/lbae.c` is filtered out of the kernel sources
and no caller references it: the base build does not compile
or depend on LBAE at all. With `FISIX_LBAE=1`, the module is
compiled in, `-DFISIX_LBAE=1` is defined, and `kernel.c` /
`lvgl_gaming.c` wire the session flow described below.

## What LBAE owns

`kernel/drivers/lbae.c` / `lbae.h` is the environment layer:

- **.deb install/run** through the existing `deb.c` path
  (`lbae_install_deb`, `lbae_run_installed`,
  `lbae_remove_package`): real `ar`/`tar` unpacking with
  gzip/xz/zstd, control-file parsing, and the installed-package
  registry (8 packages, 512 files each, 16 MiB RAM staging
  pool — see `docs/DEB.md`). Dynamic Debian binaries run via
  the real `ld-linux`/glibc from the installed libc6 package
  when their interpreter and libraries are installed
  (`docs/DYNLINK.md`); one ring-3 process at a time.
- **Installed-package registry views**
  (`lbae_package_count`, `lbae_package_summary`) backed by
  `deb.c`.
- **Linux syscall surface audit** (`lbae_syscall_audit`):
  every syscall a Debian desktop session needs, marked
  implemented / stub / missing against `linux_syscall.c` and
  `deb_linux_syscalls.h`. The gap list is below.
- **Desktop session manager** whose default session is KDE
  Plasma (next section).

There is no apt, no dependency resolution and no downloading:
`Depends:` is parsed and reported, not fetched. Installs live
in the RAM staging pool; `deb_persist()` can write them to a
FAT32 volume but nothing mounts a volume in the kernel yet.

## KDE Plasma default session — honestly staged

The LBAE session definition defaults to KDE Plasma. The
expected components, in startup order, are:

| Component | Expected path |
|---|---|
| D-Bus session bus | `/usr/bin/dbus-daemon` |
| KWin Wayland compositor | `/usr/bin/kwin_wayland` |
| Plasma shell | `/usr/bin/plasmashell` |
| Plasma session launcher | `/usr/bin/startplasma-wayland` |
| Qt6 core library | `/usr/lib/x86_64-linux-gnu/libQt6Core.so.6` |
| Qt6 GUI library | `/usr/lib/x86_64-linux-gnu/libQt6Gui.so.6` |
| KDE Frameworks core | `/usr/lib/x86_64-linux-gnu/libKF6CoreAddons.so.6` |
| Plasma workspace library | `/usr/lib/x86_64-linux-gnu/libplasma.so.6` |

Entering the desktop session (at boot, or when Gaming mode
exits on a Z-series handheld) probes the installed .deb set
for these files and attempts Plasma first. **Plasma does not
run in this foundation build.** When any component or kernel
capability is missing — which is the current state — the
session manager falls back to the existing LVGL desktop and
logs the exact blocker, for example:

```
[FisixOS] LBAE: KDE Plasma cannot start yet: missing Plasma component: D-Bus session bus (/usr/bin/dbus-daemon)
[FisixOS] LBAE: falling back to the LVGL desktop (this is not Plasma)
```

The LVGL fallback is never labelled Plasma, and installing
the files alone would not be enough: session selection also
requires every capability below, so the fallback cannot be
faked by dropping binaries into the registry.

### Remaining Plasma requirements

Mapped onto `docs/FULL-OS-3-MONTH-PLAN.md`:

- **Month 1 (Dec 2026) — foundations:** multi-process
  userspace (`fork`/`execve`/`clone`, a scheduler, `wait4`,
  real signals, threads with a real `futex`), IPC (unix-domain
  sockets, `pipe`/`pipe2`, `epoll`, `eventfd`), a mounted
  writable filesystem with `/proc`, `/dev`, `/tmp`, and
  package installs that survive reboot. D-Bus (session +
  system bus) sits on top of the socket layer.
- **Month 2 (Jan 2027) — display + Qt:** a display server
  path (KWin on Wayland needs DRM/KMS + GBM + EGL, or an X11
  server), Mesa/DRM GPU rendering or a software GL path
  (llvmpipe), Qt6 running a real app on the framebuffer, and
  the supporting libraries Plasma links (KDE Frameworks,
  fontconfig, FreeType, HarfBuzz, ICU, libstdc++, and more —
  each is a `DT_NEEDED` that must resolve from installed
  packages).
- **Month 3 (Feb 2027) — Plasma attempt + fallback:** KWin
  and the Plasma shell attempted for real, with a
  logind-like session/seat manager; if Plasma does not run,
  the LVGL desktop ships and Plasma stays the next target
  with the exact blocker named.

Until those land, the honest state is: **.deb support works
for single-process Debian binaries; Plasma is the defined
default session but does not start yet.**

## Gaming-mode interplay

On AMD Z-series handhelds, Gaming mode remains the default
entry at boot. Exiting Gaming mode enters the desktop
session: with LBAE built in that is the LBAE session (Plasma
attempt, LVGL fallback with the blocker logged); without
LBAE it is the normal LVGL desktop, exactly as before. On
non-handheld machines the LBAE desktop session is entered at
boot after the LVGL shell is drawn.

## Debian code reuse boundaries

LBAE may reuse some Debian code only where the license fits
FisixOS rules — **MIT/BSD/GPLv2 only** — with attribution
preserved in-tree and reused code clearly separated/marked.
Each component's actual license must be checked before
copying anything; if a component's license does not fit, the
behaviour is reimplemented instead and the decision noted
here. The base (non-LBAE) build must not depend on any of it,
and FisixOS's own license does not change.

This foundation build copies **no** Debian code: `lbae.c` is a
FisixOS reimplementation of the session/registry glue, and
.deb handling goes through the existing `deb.c` unpacker.
Debian binaries themselves (libc6, hello) run as installed
packages, which is execution, not code reuse.

## Syscall gap list

From `lbae_syscall_audit()` against `linux_syscall.c`.
Implemented (real behaviour, one process): `read`, `write`,
`writev`, `open`, `openat`, `close`, `fstat`, `newfstatat`,
`lseek`, `pread64`, `mmap` (anonymous + partial file-backed),
`mprotect`, `munmap`, `brk`, `arch_prctl` (FS base),
`getpid`, `gettid`, `uname`, `getcwd`, `readlinkat`
(`/proc/self/exe` only), `exit`, `exit_group`, `getrandom`
(not cryptographic).

Stubbed (answered so glibc starts, behaviour faked):
`rt_sigaction`, `rt_sigprocmask`, `ioctl` (always `-ENOTTY`),
`access`, `sched_yield`, `madvise`, `nanosleep`, `chdir`,
`gettimeofday`, `clock_gettime`, `time`, `sysinfo`, `futex`
(never waits), `set_tid_address`, `set_robust_list`, `rseq`,
`prlimit64`, `statx` (`-ENOSYS`, glibc falls back).

Missing (`-ENOSYS` today; a Plasma session needs these):
`fork` (57), `execve` (59), `clone` (56), `wait4` (61),
`kill` (62), `poll` (7), `select` (23), `pipe` (22),
`pipe2` (293), `socket` (41), `connect` (42), `accept` (43),
`bind` (49), `listen` (50), `socketpair` (53),
`epoll_create1` (291), `epoll_ctl` (233), `epoll_wait` (232),
`eventfd2` (290), `signalfd4` (289), `timerfd_create` (283),
`inotify_init1` (294), `shmget` (29), `shmat` (30),
`memfd_create` (319), `mkdir` (83), `unlink` (87),
`rename` (82), `getdents64` (217), `fcntl` (72), `dup` (32),
`dup2` (33).

## Tests

- Host: `tools/lbae_host_test.c` (build line in its header)
  covers session selection (Plasma default, fallback with the
  exact blocker, Plasma only when everything is present), the
  syscall audit, and the .deb install/registry/run/remove
  path through LBAE.
- Builds: `make -C OSC kernel` and
  `make -C OSC kernel FISIX_LBAE=1` must both pass.
- Host/QEMU only: nothing here is bare-metal verified, and no
  Plasma desktop has run.
