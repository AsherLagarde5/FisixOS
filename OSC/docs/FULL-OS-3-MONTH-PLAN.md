# FisixOS — Full-OS Plan, Dec 2026 – Feb 2027

## What this is, honestly

Asher's instruction (2026-11-30): "Give it all that over the next 3 month" —
turn FisixOS into a **full OS capable of running KDE Plasma**.

This plan is an **attempt with a fallback, not a promise**. A full Plasma
desktop in 3 months on a bare-metal kernel is unlikely, and this plan says
so up front. What *is* realistic in 3 months is:

- FisixOS becomes a real multi-process userspace OS (processes, IPC,
  a mounted filesystem, package installs that survive reboot), and
- Qt runs a real app on the FisixOS framebuffer, and
- Plasma's shell components are attempted in a test harness —

with the **GNOME-style LVGL UI as the shipping desktop if Plasma is not
ready** (that restyle is a separate, parallel job — it is not redone here).

If Plasma lands, great. If it does not, Feb still ends with a full OS,
not with nothing.

## Where FisixOS actually starts (2026-11-30, verified from the tree)

Proven, host/QEMU only — **nothing here is proven on real hardware yet**:

- Ring-3 + Linux syscall dispatcher (`docs/RING3.md`): one user process
  at a time, static ELF runs, dynamic ELF runs via real `ld-linux` +
  glibc (`docs/DYNLINK.md`). Implemented syscalls: read/write/open/
  close/mmap/brk/getpid/uname/clock_gettime/futex (stub) and a small set
  of others. `getrandom` is xorshift64 + rdtsc — **not cryptographic**.
- `.deb` support (`docs/DEB.md`): real ar/tar parsing, gzip/xz/zstd
  in-kernel, embedded .debs (libc6 trixie 2.41), registry max 8 packages
  / 512 files each, 16 MiB staging pool. **No apt, no dependency
  resolution, no downloading** — `Depends:` is parsed and reported, not
  fetched.
- Filesystems: FAT32 writer host-proven, **no volume mounted in the
  kernel at runtime yet**; FFS (`FISIXFS1`, `docs/FFS.md`); clean-room
  NTFS **read-only** in-kernel; GPT/MBR + multi-boot (`docs/RWFS-PARTITIONS-MULTIBOOT.md`).
- GUI: LVGL v9.3.0 baked in, permanent. Super Scaling (720p design,
  auto-scales to native GOP up to 32K, `docs/SUPER-SCALING.md`).
  GPU: `gpu2d` SSE2 fill/copy only — **not a GPU driver, no MMIO,
  no acceleration** (`amd_gpu` is detect-only). LVGL is software-rendered.
- Debian GUI apps today are **LVGL re-implementations** (`docs/DEB_GUI.md`,
  xcalc only). The real binary does not run. GTK/Qt/Wayland apps: no.

## What Plasma actually needs (the gap, in one list)

KDE Plasma 6 + Qt6 needs all of these. FisixOS has **none** of the
second group today:

| Needs | FisixOS today |
|---|---|
| `fork` / `execve` / `clone`, multiple processes, a scheduler, signals | One process at a time. No scheduler, no `fork`/`execve`/`clone`. `rt_sigaction` / `rt_sigprocmask` are stubs. |
| Threads, `futex` (real), `clone` | `futex` is a stub returning 0. No thread support in ring 3. |
| `epoll`, `eventfd`, `socketpair`, Unix-domain sockets, `pipe`/`pipe2` | Not implemented (`pipe2` = 293 was even mis-numbered as rseq once; rseq is 334). |
| A real filesystem: open/read/write files on disk, directories, `/proc`, `/dev`, `/tmp` | Syscalls serve memfiles (`/hello.txt`, `/sysinfo.txt`), `/dev/null`, `/dev/zero` only. No mounted volume in-kernel. `openat` is memfile-only. |
| Shared memory, file-backed `mmap`, `shm_open`, `memfd` | `mmap` is anonymous-only; file-backed mmap is partial (see `docs/DYNLINK.md` §9). |
| D-Bus (session + system bus, Unix sockets, `poll`) | Nothing. No socket layer at all. |
| A display server: Wayland compositor (KWin) or X | Nothing. LVGL draws straight to the GOP framebuffer. KWin needs DRM/KMS + GBM + EGL. None exist. |
| Mesa / GPU drivers, or a software GL (llvmpipe) | No Mesa, no DRM, no GBM, no EGL. `amd_gpu` is detect-only. |
| fontconfig, FreeType, HarfBuzz, ICU, libpng, zlib, libstdc++, libgcc_s, libm | Only libc6 is embedded. Every other library is a missing `DT_NEEDED` → ld.so `cannot open shared object file`. |
| systemd / logind-like session + seat management | Nothing. (Same blocker as the Tab S6 work: no PID namespaces, no systemd-as-PID-1 path on the kernels involved.) |
| Package management + ~hundreds of MB of Plasma/Frameworks/Qt packages | `.deb` install into RAM only, 8-package registry, no dependency resolution, no network to fetch with (no network driver: e1000 not found in QEMU, no Wi-Fi driver yet). |

The honest read: **Month 1 is all foundations. Plasma cannot start
until Month 1's gates pass.** Anyone who starts by trying to build
Plasma in December is wasting December.

## Phasing

- **Month 1 (Dec 2026) — Foundations.** Multi-process userspace,
  real files, real IPC, real package installs. No Plasma code yet.
- **Month 2 (Jan 2027) — Display + Qt.** Framebuffer display server
  (not KWin yet), Qt minimal on the framebuffer, one real Qt app.
  Plasma shell attempted only in a harness.
- **Month 3 (Feb 2027) — Plasma attempt + fallback.** Try KWin /
  Plasma shell for real; if it does not run, ship the GNOME-style
  LVGL desktop and keep Plasma as the next-quarter target, with the
  exact blocker named.

The daily FisixOS tiny-revision cron keeps running through all of
this (one tiny source-only change, build must pass). This plan's work
does **not** replace it and does not push `gui.c` until the GUI work
is settled — same rules as before.

---

## Month 1 — December 2026: Full-OS foundations

Goal: **FisixOS stops being a one-process demo and becomes an OS
that can host a userspace.**

### Week 1 (Dec 1–7): Process model

- [ ] Scheduler: preemptive round-robin over a process table
  (start with 8–16 slots), timer IRQ, per-process kernel stack,
  context switch. `proc.c` is the home for this.
- [ ] `fork` + `execve` + `exit`/`wait4`: a parent can spawn a
  child, the child can exec a new ELF, the parent can reap it.
  Copy-on-write is **out of scope** — copy the address space
  (slow, correct) and note it as a known limitation.
- [ ] Signals, minimal but real: `rt_sigaction`, `rt_sigprocmask`,
  `kill`, `SIGCHLD` delivery on child exit. The current stubs
  return 0 and lie — replace them.
- **Testable outcome:** QEMU boot, `fork` a child that prints and
  exits, parent prints the exit code; two processes interleave
  output (proves preemption, not just cooperation). Host test
  extended the same way `ring3_host_test` was extended in Nov.
- **Gate:** if the scheduler cannot preempt, stop — do not start
  Month 2 work on top of a cooperative kernel.

### Week 2 (Dec 8–14): Real files

- [ ] Mount a volume in-kernel at boot (FAT32 first — the writer
  already exists and is host-proven; FFS second). Until this lands,
  nothing else in this plan can persist.
- [ ] Real `open`/`openat`/`read`/`write`/`close`/`stat`/`mkdir`/
  `unlink` against the mounted volume; directories; `/proc`
  (at least `/proc/self/exe`, `cmdline`, `meminfo`); `/dev/null`,
  `/dev/zero`, `/dev/urandom` (real entropy source — see blocker
  below, do not ship rdtsc-xorshift as "random" for keys).
- [ ] `deb persist` terminal command: install a .deb onto the
  mounted volume so it survives reboot (the `deb_persist()`
  helper already exists; it has no command and no mounted volume
  to write to).
- **Testable outcome:** in QEMU, `deb install hello`, reboot,
  `deb list` still shows it; a ring-3 program writes a file,
  reboots, reads it back byte-identical.
- **Gate:** if files do not survive reboot, package work in
  Week 3 is meaningless — fix this first.

### Week 3 (Dec 15–21): IPC + package management

- [ ] `pipe` / `pipe2`, `socketpair`, Unix-domain sockets
  (stream, in-kernel, no network card needed), `poll`/`epoll`
  (level-triggered first), `eventfd`.
- [ ] Real `futex` (wait/wake on an address), `clone` for threads
  (shared address space, separate stacks).
- [ ] Package manager, minimal but real: dependency resolution
  from `Depends:` fields, install order, a package database on
  the mounted volume (not the 8-package RAM registry), `apt`-like
  fetch **from a local .deb directory first** — no network fetch
  until the network driver exists (see Month 2).
- [ ] Embed the next library .debs and prove the chain:
  `libgcc-s1`, `libstdc++6`, `libm` (in libc6 already — verify),
  `zlib1g`, `libpng16-16`. Each one must load via `ld-linux`
  in ring 3, not just install.
- **Testable outcome:** a ring-3 program using `libstdc++`
  (a C++ hello that throws/catches or uses `std::string`)
  runs and exits 0; a D-Bus-style test (two processes talking
  over a Unix socket, one request → one reply) passes.
- **Gate:** if `libstdc++` cannot load, Qt (Month 2) cannot
  start — this is the Qt go/no-go, decided in December, not
  discovered in January.

### Week 4 (Dec 22–31): Hardening + December review

- [ ] Fix the known ring-3 hazards before more userspace lands:
  IRQ-from-ring-3 frame hazard (`irq_common` assumes a ring-0
  frame; PIC is disabled today — fix it before enabling IRQs),
  `munmap` exact-match-only, `brk` shrink not unmapping,
  4 GiB identity-map cap documented or raised.
- [ ] December review, in QEMU, end-to-end: boot → mount → fork
  two processes → IPC → install a .deb to disk → reboot →
  everything still there. Write the results into
  `docs/FULL-OS-DECEMBER-REVIEW.md` (pass/fail per gate, no
  hand-waving).
- **Testable outcome:** the review doc exists and every Month 1
  gate is marked pass, fail, or deferred-with-reason. If any
  gate fails, January starts by fixing it — the plan slips,
  it does not pretend.
- **Asher decision needed (end of Dec):** which machine is the
  real-hardware test target — Latitude 5420 (the FisixOS target)
  or QEMU-only for another month? No real-hardware boot until
  QEMU passes **and** Asher explicitly says go. (The Tab S6
  TWRP-backup rule is separate and still stands for that device.)

## Month 2 — January 2027: Display server + Qt

Goal: **a real Qt app draws on the FisixOS screen, under a real
display server — not an LVGL re-implementation of it.**

### Week 1 (Jan 1–7): Network (unblocks package fetch)

- [ ] e1000 driver that actually works in QEMU (today: "e1000
  not found" in the QEMU boot log), then DHCP (or static IP
  first), then a minimal TCP/IP stack or a port of an existing
  minimal one — do not write a TCP stack from scratch in a week.
- [ ] `deb fetch`: download a .deb from deb.debian.org into the
  mounted volume, verify its checksum, install it. Until this
  works, every Qt/Plasma package has to be embedded by hand.
- **Testable outcome:** `deb fetch hello` (or any small package)
  downloads, installs, and runs — in QEMU, over the virtual
  network. If the network driver slips, the fallback is
  host-side download + embed, and the slip is recorded, not hidden.

### Week 2 (Jan 8–14): Display server, step 1 — framebuffer

- [ ] A display server process (ring 3, not kernel): owns the
  GOP framebuffer, takes client connections over Unix sockets,
  hands out shared-memory buffers, composites client surfaces.
  Protocol: start with a **minimal, FisixOS-native protocol**
  (surface + buffer + damage + input events) — do **not** start
  by implementing the full Wayland protocol. Wayland comes in
  Week 3, on top of this server, once the server itself works.
- [ ] Input: PS/2 keyboard + mouse events routed from the kernel
  to the focused client (the LVGL keyboard hook gap in
  `docs/DEB_GUI.md` §Remaining gaps 1 is the same class of bug —
  fix the routing once, for all clients).
- **Testable outcome:** two client programs each draw a coloured
  rectangle in their own window; the server composites both;
  clicking focuses one, typing goes to the focused one.
  Screenshot in QEMU.

### Week 3 (Jan 15–21): Qt, minimal

- [ ] Cross-build / embed Qt6 Core + Gui + Widgets (no QML yet)
  as Debian packages, with their real dependencies
  (fontconfig, FreeType, HarfBuzz, ICU, libpng, zlib,
  libstdc++). Use the Month 1 package manager, not hand-embedding.
- [ ] Qt platform plugin for FisixOS: start from Qt's `linuxfb`
  / `minimal` plugin pattern — a plugin that talks to the
  Month-2 display server (shared-memory buffers, input events).
  Software raster only; no GL yet.
- **Testable outcome:** a Qt Widgets "hello" (one window, one
  button, click → label changes) runs in ring 3 under the
  display server and is screenshotted in QEMU. This is the
  **Qt go/no-go**. If Qt cannot draw, Plasma cannot start,
  and February becomes "Qt, not Plasma" — decided here.
- **Gate:** Qt hello must run without LVGL. If it only runs
  because LVGL drew it, it does not count.

### Week 4 (Jan 22–31): Wayland, step 1 + January review

- [ ] Wayland protocol, minimal subset, on top of the Week-2
  server: `wl_display`, `wl_registry`, `wl_compositor`,
  `wl_surface`, `wl_shm` (shared-memory buffers — the
  Month-1 file-backed `mmap`/`shm_open` work pays off here),
  `wl_seat` (keyboard/pointer), `xdg_shell` (toplevel windows).
  A Qt app running with `-platform wayland` against this server
  is the target; `weston`'s simplest clients are the reference
  test, not the goal.
- [ ] January review doc (`docs/FULL-OS-JANUARY-REVIEW.md`):
  network, display server, Qt, Wayland-subset — pass/fail each.
- **Testable outcome:** the same Qt hello, unmodified, runs
  with `-platform wayland` and draws through the Wayland path.
- **Asher decision needed (end of Jan):** if Qt/Wayland passed,
  February is the Plasma attempt. If either failed, February
  is "fix Qt/Wayland" and Plasma slips to March — Asher picks,
  the plan does not pick for him.

## Month 3 — February 2027: Plasma attempt + fallback

Goal: **try Plasma for real, and ship something good either way.**

### Week 1 (Feb 1–7): Plasma's dependencies

- [ ] KDE Frameworks, tier by tier, as real packages:
  Tier 1 (no Qt deps beyond Qt itself) first, then Tier 2/3.
  Each framework must install via the package manager and
  load in ring 3. Expect this to be the slowest week — there
  are dozens of frameworks, and each one drags in dependencies.
- [ ] D-Bus, real: session bus daemon in ring 3, Unix-socket
  transport, `poll`-based dispatch, service activation.
  Plasma without D-Bus does not start — this is a hard gate,
  not a nice-to-have.
- **Testable outcome:** `dbus-daemon` runs, two test clients
  can call a method on each other through it. A Frameworks
  unit test (e.g. a KConfig read/write round-trip) passes.

### Week 2 (Feb 8–14): KWin + Plasma shell, first attempt

- [ ] KWin (Wayland compositor) — this is the hardest single
  piece. KWin needs DRM/KMS + GBM + EGL. FisixOS has none.
  Two paths, in order: (a) KWin with a software / CPU
  rendering backend on top of the Month-2 display server;
  (b) if (a) is not feasible, Mesa llvmpipe behind a minimal
  DRM shim — **this is the highest-risk item in the whole
  plan** and may consume the whole week with no working result.
  Record which path was tried and where it stopped.
- [ ] Plasma shell (`plasmashell`): panel, clock, app launcher,
  one widget. It needs KWin + D-Bus + Frameworks + QML
  (Qt Quick — not yet built in Month 2, add Qt Qml + Quick
  here, with software rendering).
- **Testable outcome:** `plasmashell` starts, draws a panel
  with a clock, and the app launcher opens. Screenshot in
  QEMU. If it crashes on a missing syscall or library, the
  exact missing piece is logged (the `LINUX SYSCALL
  UNIMPLEMENTED <n>` log from `docs/RING3.md` is the tool
  for this) and fixed or recorded as the blocker.

### Week 3 (Feb 15–21): Plasma desktop, or the fallback

- [ ] If Week 2 passed: a full Plasma session — login →
  Plasma desktop → launch a Qt app (e.g. Konsole or Dolphin,
  if they build) from the launcher → close it → log out.
  Screenshot + serial log. This is the **Plasma gate**.
- [ ] If Week 2 failed: **fallback, executed, not just
  threatened.** Ship the GNOME-style LVGL desktop (the
  parallel restyle job) as the FisixOS desktop, with the
  Qt apps from Month 2 available from it. The fallback is
  a real, good desktop — it is not "nothing". Write down
  the exact Plasma blocker (e.g. "KWin needs GBM, no GBM
  driver", "Qt Quick needs X, Y") so the next quarter
  starts from the blocker, not from zero.
- **Testable outcome:** either a Plasma desktop screenshot
  or a GNOME-style LVGL desktop screenshot, plus a written
  verdict on which one shipped and why.

### Week 4 (Feb 22–28): February review + next quarter

- [ ] February review doc (`docs/FULL-OS-FEBRUARY-REVIEW.md`):
  every gate, pass/fail, with evidence (screenshots, logs,
  test counts — same honesty standard as the Nov 10 docs).
- [ ] Real-hardware decision: if QEMU passes end-to-end,
  Asher decides whether the Latitude 5420 gets a boot test
  in March. No boot test is scheduled in this plan — it is
  Asher's call, after the QEMU evidence, with a backup of
  the laptop's data first.
- [ ] Next-quarter plan, one page: the single biggest Plasma
  blocker (if Plasma did not land) and the first three
  tasks to unblock it.
- **Testable outcome:** the review doc + the next-quarter
  page exist. The 3 months end with a written verdict, not
  with silence.

---

## What builds on existing work vs what is new

### Builds on existing work (do not rewrite)

- Ring-3 ELF loading + Linux syscall dispatcher (`ring3.c`,
  `linux_syscall.c`) — extend the syscall table, do not
  redesign the dispatcher.
- Dynamic linking via real `ld-linux` + glibc (`docs/DYNLINK.md`)
  — embed more .debs the same way (`tools/embed_deb.py`),
  then graduate to the Month-1 package manager.
- `.deb` parsing + xz/zstd decoders — reuse; add dependency
  resolution on top, not a new archive format.
- FAT32 writer + FFS + GPT/MBR — mount them, do not rewrite them.
- LVGL + Super Scaling + `gpu2d` — the shipping desktop
  (fallback) and the framebuffer the display server composites
  onto. The display server should reuse the GOP framebuffer
  path LVGL already uses.
- The host-test discipline: every stage in Nov was proven by
  a host test with a check count and 0 failures (`ring3_host_test`
  223 checks, `deb_host_test` 109 checks). Keep that standard —
  a Month-1/2/3 gate without a test count is not a pass.

### New work (the actual 3 months)

- Scheduler, `fork`/`execve`, signals, threads, real `futex`.
- Mounted filesystem + `/proc` + `/dev` + real file syscalls.
- IPC: pipes, Unix sockets, `epoll`, `eventfd`, shared memory.
- Package manager with dependency resolution + network fetch.
- Network driver (e1000 in QEMU first) + TCP/IP.
- Display server (native protocol, then Wayland subset).
- Qt6 port + FisixOS platform plugin + Qt Quick.
- D-Bus daemon.
- KWin + Plasma shell (the attempt).
- Mesa / DRM / GBM — only if the KWin software path fails;
  this is the most likely item to slip, and it is allowed to slip.

## Blockers and risks (honest list)

1. **KWin needs DRM/KMS + GBM + EGL. FisixOS has none.**
   This is the single biggest risk. The software-rendering
   path may work; the Mesa path is a multi-month job on its
   own. Probability Plasma runs in Feb: low-to-moderate.
   Mitigation: the Month-2 display server + Qt hello do not
   need KWin, so Feb still ships something even if KWin fails.
2. **Qt6's dependency tree is huge.** fontconfig, FreeType,
   HarfBuzz, ICU, libpng, zlib, libstdc++, libgcc_s — each
   one is a .deb to embed/fetch, a `DT_NEEDED` to satisfy,
   and a set of syscalls to implement. Expect the "one more
   missing library" loop for most of January. Mitigation:
   decide the Qt go/no-go in December (libstdc++ test) so
   January does not discover it late.
3. **No GPU acceleration.** Everything is software-rendered
   (LVGL today, Qt in Month 2, Plasma if it lands). 4K 60 FPS
   for a composited Plasma desktop on software rendering is
   not realistic on the target hardware — the minimum
   requirement (32 colours at 32 FPS, `docs/MINIMUM-REQUIREMENTS.md`)
   is the honest bar for the VM, and real-hardware FPS is
   unproven. Do not promise 4K 60 FPS for Plasma.
4. **No real-hardware proof.** Everything in this plan is
   proven in QEMU (OVMF) + host tests, like the Nov 10 work.
   Real hardware (Latitude 5420) may expose driver gaps
   (NVMe, xHCI, I2C HID, Wi-Fi) that QEMU hides — the
   QEMU boot log already shows NVMe/xHCI "not found" in the
   VM. A real-hardware boot test is Asher's decision, not
   this plan's, and it needs a data backup first.
5. **Size.** Plasma + Frameworks + Qt6 is hundreds of MB.
   The 16 MiB staging pool, 8-package registry, and 32 MB
   ESP image are all too small — Month 1's mounted-volume
   + package-database work is what removes those caps.
   If that work slips, Plasma cannot even be installed.
6. **No network driver yet.** Package fetch, D-Bus activation
   over the network, and any online feature all wait on the
   Month-2 network driver. The local-.deb fallback keeps
   December moving without it.
7. **Entropy / crypto.** `getrandom` / AT_RANDOM are
   rdtsc-seeded xorshift — not cryptographic. D-Bus auth,
   TLS, and any key generation need a real entropy source
   (RDRAND/RDSEED or a virtio-rng / TPM path) before they
   can be called secure. Do not ship crypto on xorshift.
8. **Asher's time and the daily cron.** The daily tiny-revision
   cron continues; this plan is extra work on top of it, not
   instead of it. If Asher's school / other projects take
   priority, the plan slips by weeks, not by pretending.
   The monthly review docs are where a slip is recorded.

## What Asher needs to decide / provide

| When | Decision / input |
|---|---|
| Start (Dec 1) | Confirm this plan's phasing: foundations first, Plasma attempt in Feb, GNOME-style LVGL as fallback. If he wants Plasma attempted earlier, say so now — the plan will warn that it will fail on missing foundations. |
| End of Dec | Real-hardware target: Latitude 5420 now, or QEMU-only for another month? No boot test without his explicit go + a backup. |
| End of Jan | If Qt/Wayland failed: February = fix Qt/Wayland, or push on to Plasma anyway? His call. |
| End of Feb | Ship verdict: Plasma desktop, or GNOME-style LVGL desktop? And: March boot test on the Latitude, yes/no? |
| Throughout | Which apps matter most (Konsole? Dolphin? a browser? a terminal?) — the Plasma attempt should prioritise *his* apps, not KDE's defaults. Also: which Plasma look — default Breeze, or a custom FisixOS theme? |
| Throughout | Test reports: when he runs a build on real hardware (only when he says go), report what the screen showed, not just "it worked / didn't". Screenshots + serial logs, like the Nov 30 QEMU GUI run. |

## How success is judged (per month)

- **December passes if:** two processes preempt, files survive
  reboot, a `libstdc++` program runs, and a Unix-socket
  request/reply works. All in QEMU, with test counts.
- **January passes if:** a Qt Widgets hello draws under the
  display server, and again via the Wayland path. Screenshots
  exist.
- **February passes if:** *either* a Plasma desktop screenshot
  exists, *or* the GNOME-style LVGL desktop ships with a
  written, specific Plasma blocker and a next-quarter plan.
  February fails only if it ends with no desktop and no
  written verdict.

## Files / references

- This plan: `docs/FULL-OS-3-MONTH-PLAN.md`
- Monthly reviews (to be written): `docs/FULL-OS-DECEMBER-REVIEW.md`,
  `docs/FULL-OS-JANUARY-REVIEW.md`, `docs/FULL-OS-FEBRUARY-REVIEW.md`
- Foundations: `docs/RING3.md`, `docs/DYNLINK.md`, `docs/DEB.md`,
  `docs/DEB_GUI.md`, `docs/FFS.md`, `docs/RWFS-PARTITIONS-MULTIBOOT.md`,
  `docs/MINIMUM-REQUIREMENTS.md`, `docs/SUPER-SCALING.md`
- GUI restyle (parallel, not this plan): the GNOME-style LVGL
  work in `gui.c` / `kernel/drivers/lvgl_*` — the fallback
  desktop for February.
- No kernel code was changed for this plan. No GitHub push was made.
