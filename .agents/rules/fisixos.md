---
trigger: always_on
description: FisixOS .fse build rules, ABI constraint, and repository hard rules for the Antigravity agent
---

# FisixOS agent rules

This repository is FisixOS. The source tree is `OSC/` under the repository
root. Open the repository root as the workspace. The `.vscode/` tasks,
launch configuration, and snippets in this repository also work in
Antigravity IDE; prefer them (for example the task
"FisixOS: Build .fse (current file)") over inventing your own build command.

## Building .fse programs

- Build `.fse` programs only through the FisixOS compile tool:
  - Windows: `OSC\tools\fisix-gcc.bat <source.c> -o <output.fse>`
    (or `OSC\tools\fisix-gcc.ps1` from PowerShell)
  - Linux/macOS: `python3 OSC/tools/fisix-gcc.py <source.c> -o <output.fse>`
- Add `--run` to build and then run the result in Flame, the host `.fse`
  runner in `OSC/tools/flame/`. If Flame has not been built yet, build it
  first (`OSC\tools\flame\build.bat` on Windows, MinGW-w64 gcc required).
- Example: `OSC\tools\fisix-gcc.bat OSC\apps\hello.c -o hello.fse --run`
- Never compile `.fse` code with MSVC `cl.exe`, and never fall back to it
  silently. Why: the `.fse` entry point `int fse_main(fisix_api_t *api)`
  uses the System V calling convention, where the `api` pointer arrives in
  register RDI. The Microsoft ABI passes the first argument in RCX instead,
  so MSVC-built code reads its API pointer from the wrong register and
  crashes under FisixOS and Flame. MSVC also cannot bridge this with
  `__attribute__((sysv_abi))`; MinGW-w64 gcc or clang with an ELF/System V
  target is required. This is documented in `OSC/boot/fse.h` and
  `OSC/tools/flame/build.bat`.
- A `.fse` program has no libc. The `fisix_api_t` table in `OSC/boot/fse.h`
  (`api->print`, `api->print_u64`, `api->print_newline`, `api->read_key`,
  `api->poll_key`, `api->sleep_ms`, `api->file_read`, `api->file_write`,
  and the other members declared there) is its only interface to FisixOS.
  Do not invent API members; check `OSC/boot/fse.h` first.

## Repository hard rules

- Never modify any folder with "cline" in its name.
- Source-only pushes: never commit or push binaries, logs, images, `.fse`,
  `.exe`, or `.vsix` files. Generated `.fse` outputs are build artifacts.
- Professional vibe: no swearing in code, comments, docs, or commit
  messages.
- Do not change the project license.
- Report testing honestly: say exactly what was built and run, and what was
  not tested (for example, host-tested only versus tested on real hardware
  or in a real Windows IDE). Never claim a build or feature works before it
  has actually been tested.
- Do not bundle unrelated unpushed local work into a push.
