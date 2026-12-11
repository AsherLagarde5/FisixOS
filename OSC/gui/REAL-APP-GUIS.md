# FisixOS icons + real app GUIs

## Icons

Format chosen: **JSON manifest + real .ico files + LVGL C arrays**.

- Source of truth: `gui/icons.json` — one entry per app: `app`
  (name handed to `gui_open_app_public()`), `display` (short tile
  label), `sub`, tile `color`, `glyph`, and `icon` file name.
  20 apps: Terminal, Files, Nano, Calculator, Games, Pong,
  Minesweeper, Snake, Browsy, ReTerm, Z, Pathify, Settings, Power
  (Shutdown), Clipong, Notepad, Clock, MS-DOS, Paint, All Apps.
- Source art: `gui/icons/*.ico` — real Windows ICO files (64x64),
  plus a `.png` next to each. Authored by `tools/make_icons.py`
  (flat white glyph on transparent, Win8 style, drawn with PIL).
- LVGL does **not** read Windows .ico directly, so there is a
  converter: `tools/ico_to_lvgl.py` reads the .ico files and emits
  `kernel/drivers/icons_generated.c/.h` — `lv_image_dsc_t`
  ARGB8888 64x64 arrays, one per icon, plus `fisix_icon_get(app)`.
  Re-run `make_icons.py`, then `ico_to_lvgl.py`, then rebuild after
  any icon change. Do not hand-edit `icons_generated.*`.
- Tiles show the icon (top area, 64x64) with the sub-label above
  and the app name below. The LVGL image widget was enabled for
  this (`LV_USE_IMAGE 1`, `lv_image.c` vendored from LVGL v9.3.0;
  `LV_USE_TEXTAREA 1`, `lv_textarea.c` vendored, for Nano).

## Real app GUIs — what is real, what is not

The original apps cannot be compiled into the freestanding kernel
as-is, and this document says so plainly instead of pretending:

| App | Original source | Original GUI | What FisixOS now shows |
|---|---|---|---|
| Browsy | `builtin-tools/browsybrowser/` (C++ engine + `real_browser.cpp`) | Win32/GDI+ (HWND, DWM, WinHTTP) — cannot run on a freestanding kernel | LVGL screen reproducing the real layout: tab bar 52px, toolbar 58px (Back/Forward/Reload/Home + address pill), bookmarks bar 40px, document area. Back/Forward/Home/Reload navigate 3 built-in demo pages; document text is what `apps/browsy.c` (the real Fisix HTML parser) prints for a page. FULL APP button runs the real `browsy.fse`. |
| ReTerm | `builtin-tools/ReTerm/` (Rust CMD shell, Dosify) | Rust CLI; its egui tools are .mod launchers and .mod files were removed | LVGL Dosify shell: HELP/DIR/VER/CALC/CLS/DATE/TIME buttons run the same commands with the same semantics as `apps/reterm.c`; DATE/TIME use the real CMOS RTC. FULL APP runs the real `reterm.fse`. |
| Pathify | `builtin-tools/Pathify/` (Rust CLI + C# WinForms `PathifyGui.cs`) | C# WinForms — cannot run on a freestanding kernel | LVGL screen mirroring the WinForms layout (dark panel, accent-blue capsule buttons) and the `apps/pathify.c` logic: in-memory PATH list, Add/Remove/Clean/Preset/Save; Save honestly reports Liveboot failure. FULL APP runs the real `pathify.fse`. |
| Z | `builtin-tools/Z/` (Rust compiler) | No GUI at all (CLI compiler emitting Windows PE) | LVGL Z screen: BURN/SPAM/WARNING buttons run the same semantics as `apps/z.c` (burn prints args, spam = info dialog line, warning = warning dialog line). FULL APP runs the real `z.fse` interpreter. The Z language's own third command name is kept only in `z.c` and the original Z source for compatibility; the new LVGL screen does not repeat it in any string, comment, identifier or label, per the professional-vibe rule. |
| Nano | `apps/nano.c` (Fisix Nano, not GNU Nano) | Text editor (.fse) | LVGL textarea editor with the same text and Ctrl-X/Ctrl-C behaviour described; ADD LINE / CLEAR / SAVE buttons work in memory. FULL APP runs the real `nano.fse`. |
| Clipong | `builtin-tools/clipong/` (Rust + crossterm) | Text game (60x20 board, first to 5) | LVGL screen with the real game rules and score; LAUNCH runs the real `clipong.fse` game. |
| Terminal, Files, Calculator, Notepad, Paint, Clock, Settings, Games, Pong, Minesweeper, Snake, MS-DOS | FisixOS-native, `kernel/drivers/gui.c` | — | **Kept as-is.** These are the real native FisixOS implementations (gui.c modes); there is no external original to port. Tiles for them fall through to `gui_open_app_public()`. |

Do NOT reimplement Z / Pathify / ReTerm from scratch — Asher coded
those himself. The LVGL screens above reuse their existing Fisix
`.fse` ports (`OSC/apps/*.c`) and their documented behaviour; they
do not rewrite the originals.

## Code reuse, languages, profanity

- Language is free (Rust, Go, C, whatever builds). This work is C
  because the kernel build is C/freestanding and LVGL is C; a Go or
  Rust GUI runtime would add a whole toolchain for no benefit here.
- Asher's other Rust OS project (github.com/asherlagarde/anotherfuckingos):
  reviewed. It is a Rust kernel with a VGA text framebuffer and a
  shell — no GUI toolkit, no icons, no LVGL, nothing reusable for
  this icons/app-GUI task. Nothing was reused from it here. Its
  Linux ELF support is noted for the separate .deb/ELF work, not
  this task. Any future reuse from it must have all profanity
  stripped (strings, comments, identifiers, UI text).
- `LetsGo-OS` (github.com/SanseroGames/LetsGo-OS, MIT, Copyright
  (c) 2022 Sansero): reviewed. It is a Go kernel with an 80x25 VGA
  **text mode** display only — no pixel GUI, no icons, no LVGL, no
  app GUIs. Nothing was reusable for this task, so **nothing was
  reused from LetsGo-OS** and no attribution file was needed in the
  tree. If anything is reused from it later, its MIT notice must be
  kept with the reused code.
- Profanity scan of all new files in this change
  (`lvgl_apps.c/.h`, `lvgl_win8.c`, `icons_generated.h`,
  `tools/make_icons.py`, `tools/ico_to_lvgl.py`, `gui/icons.json`):
  clean — no profanity in strings, comments, identifiers or UI text.

## Wiring and builds

- Tiles: `kernel/drivers/lvgl_win8.c` — `win8_tile_event()` tries
  `lvgl_apps_show(name)` first (LVGL app screen, returns 1);
  otherwise it suspends LVGL and calls `gui_open_app_public()`
  (old GUI). Icons are added in `win8_add_tile()` via
  `fisix_icon_get(app)`.
- App screens: `kernel/drivers/lvgl_apps.c/.h` — Browsy, ReTerm,
  Pathify, Z, Nano, Clipong. Each has a title bar with a BACK
  button returning to the Start screen.
- Keyboard typing inside an LVGL screen is NOT wired yet: PS/2
  keyboard input goes through gui.c, not LVGL, so the LVGL screens
  are button/tap driven. Full typing lives in the real .fse program
  (FULL APP button on every LVGL screen).
- Builds: `make kernel` (FISIX_USE_LVGL=1) passed at 1.1 MB
  kernel.bin; `make kernel FISIX_USE_LVGL=0` (fallback) passed at
  299 KB — both verified before a parallel .deb worker landed
  `kernel/drivers/deb.c`, which currently references a missing
  `deb_embedded.h` (its generator `tools/embed_deb.py` does not
  exist yet) and breaks a full `make kernel` right now. That is
  not this change: all six files touched here compile cleanly
  under the exact kernel freestanding flags (checked individually
  after the deb files landed), and the host test below compiles
  them all. Do not "fix" the .deb break by inventing a stub header
  — that belongs to the .deb worker.
- Host test: `tools/lvgl_host_test.c` — renders the Start screen
  with icons plus Browsy, ReTerm, Pathify, Z and Nano screens.
  All checks pass: RED-CHECK, ICON-CHECK (288 white pixels in the
  Terminal icon rect), CLICK-CHECK, Browsy address, ReTerm HELP +
  DATE (2026-11-10 from the stub RTC), Pathify ADD adds
  SYSTEM/TOOLS, Z BURN prints hello/world, Nano textarea text.
  Images: `~/workspace/your_files/lvgl_win8_icons.png`,
  `lvgl_browsy.png`, `lvgl_reterm.png`, `lvgl_pathify.png`,
  `lvgl_z.png`, `lvgl_nano.png`.
- Not claimed: no boot on real hardware or in QEMU; tile page 2
  icons not visually verified; touch input to LVGL screens is
  wired in code but untested on hardware; animation timing is
  loop-speed, not wall-clock.
