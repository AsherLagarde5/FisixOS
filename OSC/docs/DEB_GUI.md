# Debian GUI apps on FisixOS — the LVGL bridge (stage 5)

## Decision: option (a) — native logic, rendered through LVGL

A Debian GUI app is bridged by re-implementing its UI as LVGL
widgets and its logic as native FisixOS C, in the same style as
the existing `lvgl_apps.c` screens for Browsy/ReTerm/Pathify/Z.
The app's real binary is **never executed**: it is installed by
the real `.deb` installer, staged, classified, and then — instead
of being refused as unrunnable — handed to the bridge by
`deb_run()` when the package/binary is registered there.

## Why option (b) was rejected

A minimal X11/Wayland-compatible shim / framebuffer bridge that
runs the app's own drawing calls would need, in order:

1. **Running the binary at all.** Debian GUI binaries are
   dynamic Linux x86-64 ELFs. FisixOS has no ring-3 jump, no
   user page tables, no frame allocator, no dynamic linker and
   no Linux `syscall` handling (see `docs/DEB.md` — the static
   ELF loader stops at the entry point for exactly this
   reason). A shim cannot map drawing calls from a program
   that cannot start.
2. **glibc and the X libraries.** `xcalc` alone needs
   `ld-linux-x86-64.so.2`, `libXaw.so.7`, `libXt.so.6` and
   `libX11.so.6` (proven below); a GTK/Qt app needs far more.
   None of those exist on FisixOS.
3. **An X server.** Even with the libraries, X11 is a wire
   protocol spoken to a server that owns the display, input,
   fonts and window management. Writing a server that speaks
   enough X11 + Xt/Xaw widget behaviour to run a real client
   is a multi-month project, not a bridge — and it would still
   be blocked by (1) and (2).
4. **Wayland is no easier**: it needs the same execution
   environment plus a compositor.

So (b) is not a smaller step than (a); it is the whole
"all the way" Linux-compatibility job (ring-3, syscalls,
dynamic linker — a separate effort already tracked in
memory). Option (a) is the only path that displays a Debian
GUI app and takes input on FisixOS today, and it is honest
about what it is: a per-app native re-implementation, not the
original binary running.

## The one bridged app: xcalc

| Field | Value |
|---|---|
| Debian package | `x11-apps` 7.7+9 (bookworm, amd64) — "X applications", includes "xcalc, a scientific calculator desktop accessory" ([packages.debian.org/bookworm/x11-apps](https://packages.debian.org/bookworm/x11-apps)) |
| Binary | `/usr/bin/xcalc` (49,104 bytes, staged from the .deb) |
| Original UI | X11 / Xt / Xaw, TI-30-style (or HP-10C in `-rpn` mode) |
| Bridge | `kernel/drivers/deb_gui.c` — LVGL screen + fixed-point calculator core |
| SHA-256 of the real .deb | `6a417523c5321d2ab810159d012e3e656e8f2a5e88638071720d60e612b48921` (`tools/x11-apps_7.7+9_amd64.deb`, 665,972 bytes) |
| Repacked for FisixOS | `tools/x11-apps-gz.deb` (xz tars → gzip, same files; `tools/deb_repack_gz.py`) |

### What the bridge does

- LVGL keypad in the real xcalc's basic layout: `C`, `+/-`,
  `/`, `*`, digits, `.`, `+`, `-`, `=`; right-aligned display.
- Calculator logic in native C, fixed-point int64 scale
  1,000,000 (no floating point — the freestanding kernel has
  no libm/FP runtime to rely on, no libc `snprintf`).
- Click input via the LVGL pointer path and key input via
  `deb_gui_feed_key()` (`0`-`9`, `.`, `+ - * /`, `=`, `C`).

### What it does not do (stated on the screen too)

- The real `/usr/bin/xcalc` binary does not run. In a build
  without LVGL, `deb_run("x11-apps", "./usr/bin/xcalc")`
  still refuses it: `dynamic Linux ELF, needs interpreter
  /lib64/ld-linux-x86-64.so.2 (needs libXaw.so.7, libXt.so.6,
  libX11.so.6)`.
- No scientific keys (sqrt, trig, log, `x^2`, `1/x`), no RPN
  mode, no X resources / geometry / colours from the original.
- Fixed-point limits: at most 12 digits entered, 6 fractional
  digits, `*` and `/` capped at integer part 1,000,000
  (wider for `+`/`-`); division by zero shows `Error`.
- No clipboard, no window management, no multi-window: the
  bridge is one full-screen LVGL screen, like the other app
  screens.

## How it is wired in

- `kernel/drivers/deb_gui.{h,c}` — registry
  (`deb_gui_is_bridged` / `deb_gui_show` /
  `deb_gui_show_app` / `deb_gui_feed_key` /
  `deb_gui_display_text`) plus the xcalc screen and core.
  Adding a second app means one registry row, one screen
  builder, and one logic core — no change to the bridge
  plumbing.
- `kernel/drivers/lvgl_apps.c` — `lvgl_apps_show("XCALC")`
  dispatches to the bridge; anything unregistered still falls
  through to the old gui.c path.
- `kernel/drivers/lvgl_win8.c` — an `XCALC` tile on the
  Start screen's second page ("DEBIAN .DEB").
- `kernel/drivers/deb.c` — `deb_run()` checks the bridge
  (only when `FISIX_USE_LVGL` is on) before refusing a
  dynamic ELF: it resumes LVGL (the terminal runs with LVGL
  suspended) and shows the bridged screen, returning
  `DEB_OK`. Unregistered binaries are refused exactly as
  before.
- `kernel/drivers/deb.c` / `deb.h` — two limits raised so
  the real x11-apps package installs at all: the decompressed
  tar scratch buffer 2 MiB → 4 MiB (its `data.tar` is
  2,549,760 bytes; its files, 2,476 KiB installed, still fit
  the 4 MiB staging pool) and `DEB_MAX_FILES_PER_PACKAGE`
  64 → 256 (x11-apps has 142 files; 118 staged, the rest are
  directories).

## What a Debian GUI app can and cannot do now

| Capability | Status |
|---|---|
| Install a real GUI .deb (gz-repacked) | Yes — x11-apps 7.7+9 installs, 118 files staged |
| See the app's UI on the FisixOS GUI | Yes, for bridged apps — native LVGL re-implementation |
| Click buttons / type keys and get results | Yes, for bridged apps — proven in the host test |
| Run the app's real Linux binary | No — dynamic ELF, no ring-3 / linker / glibc / X server |
| Run an unbridged GUI .deb (e.g. xclock, xeyes) | No — `deb_run` refuses it with the interpreter reason; bridging it means writing its LVGL screen + logic |
| GTK/Qt apps, Wayland apps | No — same blockers, and far larger UI surfaces to re-implement |
| Install an xz/zstd .deb without repacking | No — repack with `tools/deb_repack_gz.py` first (unchanged) |
| Persist an install across boots | Only via build-time embedding (`tools/embed_deb.py`, as in `docs/DEB.md`) |

## Trying it (kernel / terminal)

```text
# On the host, from OSC/ (x11-apps_7.7+9_amd64.deb already in tools/):
python3 tools/deb_repack_gz.py tools/x11-apps_7.7+9_amd64.deb tools/x11-apps-gz.deb
cp tools/x11-apps-gz.deb debs/
python3 tools/embed_deb.py
make kernel            # rebuilds with the baked-in .deb
# In the FisixOS terminal:
deb install x11-apps
deb run x11-apps ./usr/bin/xcalc     # opens the bridged XCALC screen
# ... or tap the XCALC tile on the Start screen's second page.
```

## Proof

- Host LVGL test: `tools/lvgl_host_test.c` (XCALC section),
  log `tools/deb_gui_host_test.log` — the bridge section
  prints 4 PASS lines (click `2+3=` shows `5`; keys `7*8=`
  show `56`, `1.5+2.25=` show `3.75`, `5/0=` shows `Error`)
  plus registry/show/display/BACK confirmations; the whole
  log has 7 PASS lines and 0 FAIL lines. The full LVGL host
  test passes its earlier checks unchanged.
- Screenshot (rendered by the host test, 1280x720):
  `tools/lvgl_xcalc.png` — display `5` after clicking
  `2 + 3 =`, keypad and honesty note visible.
- `.deb` host test: `tools/deb_host_test.c` §10, log
  `tools/deb_host_test.log` — **46 checks, 0 failures**,
  including x11-apps installing, xcalc classified DYNAMIC
  with the X libraries named, and `deb_run` refusing it in
  the no-LVGL build.
- Kernel builds: plain `make kernel` does **not** currently pass
  in this tree, in either LVGL mode — but the failure is entirely
  in the parallel "all the way" job's in-progress work, not this
  stage: `kernel/drivers/xz/xz_private.h` fails with
  `xz_config.h: No such file or directory`, and the link then
  fails on `ffs_core.c` needing libc `strlen`/`memcmp`/`strchr`
  and `deb_xz.c` needing `xz_dec_init`/`xz_dec_run`/
  `xz_dec_end`/`xz_crc32_init` from the unfinished xz decoder.
  With only the unfinished `kernel/drivers/xz/` dir excluded,
  every stage-5 file compiles cleanly under the kernel CFLAGS
  (`-Wall -Wextra`, freestanding) in both `FISIX_USE_LVGL=1`
  and `=0` (zero warnings/errors naming `deb_gui.c`, `deb.c`,
  `lvgl_apps.c`, `lvgl_win8.c`), and the link then fails only
  on those same `ffs_core`/`deb_xz` symbols. Evidence:
  `tools/deb_gui_kernel_build.log`. Do not claim a kernel
  binary was produced: `kernel.bin` in the tree is stale.
- Not claimed: a real-hardware boot. All rendering/input
  proof is from the host test, as before.

## Remaining gaps

1. **Keyboard into LVGL.** The PS/2 keyboard path feeds
   `gui.c`, not LVGL (pre-existing, see `lvgl_apps.h`).
   `deb_gui_feed_key()` is the hook the kernel keyboard path
   should call; until then, bridged apps are click-driven on
   device and key-driven only in the host test.
2. **One app.** Only xcalc is bridged. The next cheapest
   candidates from the same package are `xclock` (display
   only, almost no input) and `xeyes` (pointer tracking);
   each needs its own screen + logic, and none of them makes
   the real binary run.
3. **The real binary still cannot run.** That needs the
   "all the way" work: ring-3 + page tables, Linux syscalls,
   a dynamic linker, glibc, and an X server or equivalent.
   This bridge deliberately does not pretend to be that.
4. **xz/zstd in-kernel** is still missing (repack step
   unchanged); an xz decoder would remove the repack step
   for GUI .debs too.
5. **No icon** for the XCALC tile yet (`icons_generated.c`
   has none; the tile renders without one).
