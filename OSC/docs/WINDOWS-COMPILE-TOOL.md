# FisixOS compile tool on Windows

`OSC/tools/fisix-gcc.bat` (and `fisix-gcc.ps1`) builds a FisixOS `.fse`
application on Windows from plain `cmd` or PowerShell. No `sh` and no
WSL are needed. VS Code, Antigravity IDE, and Visual Studio 2026 each
get additional integration on top of the same tool; those are listed
separately below so it is clear what each IDE does and does not get.

## Why a special tool at all: the ABI rule

A `.fse` entry point is:

```c
int fse_main(fisix_api_t *api);
```

FisixOS calls it with the x86-64 **System V** calling convention: the
API pointer arrives in register **RDI**. Windows compilers default to
the **Microsoft x64** calling convention: the first pointer argument
arrives in **RCX**.

So a `.fse` compiled the ordinary Windows way reads its API pointer
from the wrong register and crashes. In particular:

- **MSVC `cl.exe` must never compile `.fse` code.** It cannot emit
  System V code for this entry point. Visual Studio is used only as
  an editor, build driver, and launcher (see below).
- **MinGW-w64 GCC alone is not sufficient either.** It targets
  Windows PE/COFF objects with the Microsoft ABI by default, while
  the `.fse` pipeline (`tools/fse.ld`, `tools/make_fse.py`) expects
  an ELF object it can extract a flat binary from and find
  `fse_main` in. MinGW is still useful on Windows for building
  Flame itself, which is an ordinary Windows program.

The compile tool therefore looks for a compiler that can emit
System V code in an ELF object, in this order:

1. **Clang with an ELF target** (`clang --target=x86_64-unknown-elf`,
   with `lld` for linking) — the recommended Windows setup.
2. **`x86_64-elf-gcc`** (a bare-metal ELF cross GCC).
3. **`x86_64-linux-gnu-gcc`** (a Linux-target cross GCC).
4. MinGW GCC only if it is verified to actually emit System V code
   in a usable object format; otherwise it is rejected with an
   explanation rather than silently producing a broken `.fse`.

If only MSVC is found, the tool stops and explains the System V vs
Microsoft ABI blocker instead of falling back to `cl.exe`.

## Prerequisites on Windows

- **Python 3** (`py`, `python`, or `python3` on `PATH`). The tool
  core and `tools/make_fse.py` are Python.
- **Clang + lld** (recommended), or an `x86_64-elf-gcc` /
  `x86_64-linux-gnu-gcc` cross compiler, on `PATH`.
- Optional, to run what you build: **Flame**, built once with
  `OSC/tools/flame/build.bat`, producing
  `OSC/tools/flame/flame.exe`. Flame is a normal Windows program, so
  building it with MinGW-w64 is fine; the ABI rule above applies to
  `.fse` code, not to Flame.

## Plain cmd / PowerShell usage

From the repository root (the folder containing `OSC/`):

```bat
OSC\tools\fisix-gcc.bat OSC\apps\hello.c -o hello.fse
```

```powershell
.\OSC\tools\fisix-gcc.ps1 OSC\apps\hello.c -o hello.fse
```

Options:

- `-o <output.fse>` — output file.
- `--run` — build, then run the result in Flame
  (`OSC/tools/flame/flame.exe`). If Flame has not been built yet, the
  tool says so instead of failing obscurely.
- `--diagnostics-format=msvc` — emit diagnostics as
  `file(line,col): error FISIXnnn: message` so Visual Studio's Error
  List can parse them. The default format is GCC-style
  `file:line:col: severity: message`, which VS Code and Antigravity
  IDE parse.
- `-I`, `-D`, `-O*`, `-Wall` / `-Wextra` are passed through to the
  compiler. The freestanding flags and `-I OSC/boot` are always
  applied. `--help` prints the full list.

Exit codes are truthful: a failed compile exits non-zero.

## What each IDE gets

### VS Code

Open the repository root as the workspace folder. The `.vscode/`
configuration at the repository root provides:

- **Tasks** (`tasks.json`): build the current `.c` file to a `.fse`
  (the default build task, **Ctrl+Shift+B**), build and run in Flame,
  build Flame itself on Windows, and clean generated `.fse` outputs.
  A custom problem matcher puts `fisix-gcc` diagnostics in the
  Problems panel with the correct file, line, and column.
- **Launch** (`launch.json`): run the built `.fse` in Flame, with the
  build task as a pre-launch task. This is a run launch; it is not
  source-level debugging of the `.fse` unless a MinGW `gdb` setup is
  explicitly configured for Flame itself.
- **IntelliSense** (`c_cpp_properties.json`): include path
  `OSC/boot` and freestanding defines, configured so IntelliSense
  does not pretend MSVC can build `.fse` code.
- **Snippets** (`fisix.code-snippets`): an `fse_main` skeleton and
  API call snippets.
- **Recommendations and settings** (`extensions.json`,
  `settings.json`): the C/C++ extension recommendation and minimal
  file associations / task defaults. Your theme and unrelated
  preferences are not overridden.

### Antigravity IDE

Antigravity IDE is a VS Code fork and uses the same workspace
configuration format, so the `.vscode/` integration above — tasks,
launch, IntelliSense, snippets — works there unchanged: open the
repository root and use **Ctrl+Shift+B** the same way.

On top of that, the Antigravity agent rule shipped at
`.agents/rules/fisixos.md` (`trigger: always_on`)
tells Antigravity's agent the FisixOS rules that matter here: build
`.fse` apps only through `OSC/tools/fisix-gcc.bat` / `.ps1`, never
MSVC, why (System V RDI vs Microsoft RCX), how to run in Flame, and
the repository rules (source-only pushes, professional tone, honest
tested/untested reporting).

### Visual Studio 2026

There is **no Visual Studio 2024** major release. The sequence is
Visual Studio 2022, then **Visual Studio 2026**. The integration in
`OSC/tools/visual-studio/` is therefore a Visual Studio 2026 setup
kept in Visual Studio 2022-compatible format, so the same solution
also opens in Visual Studio 2022. (In 2024, Visual Studio 2022 is
what you would have had.)

- `FisixOS.sln` / `FisixHello.vcxproj` — a **Makefile project**
  (`ConfigurationType=Makefile`, Debug/Release x64). Build, Rebuild,
  and Clean run `fisix-gcc.bat` on `OSC/apps/hello.c` with
  `--diagnostics-format=msvc`, so compiler errors land in the Error
  List. The output is `hello.fse` under the project's
  `bin\<Configuration>\` folder. `PlatformToolset` is `v143` (the
  Visual Studio 2022 toolset) for compatibility; Visual Studio
  2026's own toolset is `v145`, and since the Makefile command lines
  do the real work, retargeting either way does not change the
  `.fse` build.
- **F5** launches `OSC/tools/flame/flame.exe` with the built `.fse`
  (build Flame first; see Prerequisites). This is a run launch, not
  source-level debugging of the `.fse` inside Flame.
- `fisix.props` — a property sheet defining `FisixOscDir`,
  `FisixGccBat`, the Flame path, and the `OSC/boot` IntelliSense
  include path, with the ABI warning in comments.
- `fisix.targets` — a custom build rule: add a source as a
  `FisixApp` item in a project that imports it, and that file builds
  to a `.fse` through `fisix-gcc.bat --diagnostics-format=msvc`
  instead of `cl.exe`. Do not list the same source both as a
  `FisixApp` item and in a Makefile project's build command line; it
  would be built twice.

There is no VSIX extension. An unbuilt, untested VSIX skeleton would
be fake support, so Visual Studio support is the project / property
sheet / targets integration above.

## First test on a Windows PC

1. Install Python 3 and Clang + lld, and confirm `py --version` and
   `clang --version` work in a fresh terminal.
2. Build Flame once: run `OSC\tools\flame\build.bat` and confirm
   `OSC\tools\flame\flame.exe` exists.
3. Plain terminal check, from the repository root:
   `OSC\tools\fisix-gcc.bat OSC\apps\hello.c -o hello.fse --run`
4. **VS Code / Antigravity IDE:** open the repository root folder,
   open `OSC/apps/hello.c`, press **Ctrl+Shift+B**. Then use the
   build-and-run task (or the launch configuration) to run it in
   Flame. Introduce a deliberate syntax error once and confirm it
   appears in Problems at the right line, then undo it.
5. **Visual Studio 2026:** open `OSC\tools\visual-studio\FisixOS.sln`,
   choose Debug x64, **Build** (Ctrl+Shift+B), then **F5** to launch
   Flame with the built `hello.fse`. Introduce a deliberate syntax
   error once and confirm it appears in the Error List, then undo it.

## Honest limits

This integration was written and host-tested on Linux (configuration
files parse, XML is well-formed, the diagnostics formatter and the
Python core are exercised there). It has **not** yet been run on a
real Windows machine, in real VS Code / Antigravity IDE, or in real
Visual Studio 2026 / 2022. The first-test steps above are the proof
run; if a step behaves differently on Windows, that result wins over
anything written here.
