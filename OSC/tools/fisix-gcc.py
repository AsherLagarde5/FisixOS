#!/usr/bin/env python3
"""fisix-gcc - build FisixOS .fse programs on Windows, Linux, and macOS.

This is the cross-platform core behind the native Windows wrappers
fisix-gcc.bat (cmd) and fisix-gcc.ps1 (PowerShell), so building a .fse
on Windows no longer needs sh or WSL. The POSIX tools/fisix-gcc script
is unchanged and keeps working on Linux.

Usage:
  fisix-gcc.py <source.c> [more.c ...] -o <output.fse> [options]
  fisix-gcc.bat apps\\hello.c -o hello.fse --run
  fisix-gcc.ps1 apps\\hello.c -o hello.fse --run

Why the compiler choice is strict:
  A .fse entry point is int fse_main(fisix_api_t *api), called with the
  System V AMD64 calling convention (first argument in RDI), and the
  file is linked as a flat ELF image with tools/fse.ld. A compiler
  that targets Windows (MSVC cl.exe, or MinGW-w64 gcc producing PE/COFF
  objects) uses the Microsoft x64 calling convention (first argument
  in RCX) and cannot link that ELF image, so its output would crash
  under FisixOS and Flame. This tool therefore only accepts a
  compiler after a probe build proves it emits an ELF x86-64 System V
  image, and it never falls back to MSVC cl.exe.

Compiler search order (first probe-verified compiler wins):
  1. --compiler PATH, or the FISIX_GCC environment variable
  2. clang, with --target=x86_64-unknown-elf (and -fuse-ld=lld when
     ld.lld is available; this is the recommended Windows route)
  3. x86_64-elf-gcc
  4. x86_64-linux-gnu-gcc
  5. gcc / x86_64-w64-mingw32-gcc, only if the probe proves ELF
     x86-64 System V output (plain MinGW gcc fails this probe: even
     with -mabi=sysv the object format stays PE/COFF)

make_fse.py needs objcopy and nm. Their prefix is chosen to match the
compiler: "llvm-" when llvm-objcopy and llvm-nm are present (the
clang/LLVM route), the cross prefix (for example x86_64-linux-gnu-)
when those tools are present, otherwise the plain objcopy/nm.

Exit codes are truthful: 0 only when the .fse was built (and, with
--run, Flame also exited 0); 2 for usage errors; otherwise the
failing compiler / make_fse.py / Flame exit code, or 1 when no
suitable tool could be found.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

# Freestanding flags, identical to the POSIX tools/fisix-gcc script.
# -O2 and -Wall are defaults only: a user -O*/-W* flag is appended
# after these, so the last one wins, as with a normal compiler driver.
BASE_FLAGS = [
    "-ffreestanding",
    "-nostdlib",
    "-fno-stack-protector",
    "-fno-pic",
    "-fno-pie",
    "-no-pie",
    "-m64",
    "-O2",
    "-Wall",
]

DIAGNOSTIC_CODES = {
    "error": ("error", "FISIX1001"),
    "fatal error": ("error", "FISIX1001"),
    "warning": ("warning", "FISIX1002"),
    # MSVC has no "note" severity in the Error List; surface notes as
    # warnings with their own code so they are not silently dropped.
    "note": ("warning", "FISIX1003"),
}

# gcc/clang style:  file.c:10:5: error: message
#                   file.c:10: warning: message
# The lazy file group keeps Windows drive letters (C:\...) intact:
# "C" alone cannot match because what follows must be :line:.
_GCC_DIAGNOSTIC = re.compile(
    r"^(.+?):(\d+)(?::(\d+))?: (fatal error|error|warning|note): (.*)$"
)


def convert_diagnostics(text, fmt):
    """Convert compiler diagnostics between gcc and MSVC styles.

    fmt="gcc" returns the text unchanged (file:line:col: severity:
    message). fmt="msvc" rewrites each diagnostic line to the form
    Visual Studio's Error List parses:
        file(line,col): error FISIX1001: message
        file(line,col): warning FISIX1002: message
        file(line,col): warning FISIX1003: message   (gcc "note")
    Lines that are not diagnostics (source excerpts, caret markers,
    linker messages) pass through unchanged in both formats.
    """
    if fmt == "gcc":
        return text
    if fmt != "msvc":
        raise ValueError("unknown diagnostics format: %r" % (fmt,))
    out_lines = []
    for line in text.splitlines():
        match = _GCC_DIAGNOSTIC.match(line)
        if not match:
            out_lines.append(line)
            continue
        path, line_no, col_no, severity, message = match.groups()
        msvc_severity, code = DIAGNOSTIC_CODES[severity]
        location = "%s(%s,%s)" % (path, line_no, col_no) if col_no else \
            "%s(%s)" % (path, line_no)
        out_lines.append("%s: %s %s: %s" %
                         (location, msvc_severity, code, message))
    result = "\n".join(out_lines)
    if text.endswith("\n") and result:
        result += "\n"
    return result


HELP = """\
usage: fisix-gcc <source.c> [more.c ...] -o <output.fse> [options]

Build a FisixOS .fse program. On Windows use fisix-gcc.bat (cmd) or
fisix-gcc.ps1 (PowerShell); both call this script with the first
Python they find (py -3, then python, then python3).

options:
  -o <output.fse>            output file (required)
  --run                      after building, run the .fse in Flame
                             (tools/flame/flame.exe on Windows)
  --diagnostics-format=gcc   compiler diagnostics as-is (default):
                             file:line:col: error: message
  --diagnostics-format=msvc  diagnostics for Visual Studio's
                             Error List:
                             file(line,col): error FISIX1001: message
  --compiler PATH            compiler to use (or set FISIX_GCC);
                             must pass the ELF/System V probe below
  --flame PATH               Flame executable for --run
                             (or set FISIX_FLAME)
  -I <dir> / -I<dir>         add an include directory (repeatable)
  -D <name[=value]>          define a macro (repeatable)
  -U <name>                  undefine a macro (repeatable)
  -O<level>                  optimization level (default -O2)
  -W<warning>                warning flag (default -Wall;
                             -Wextra, -Werror, -Wno-* all pass through)
  -std=<standard>            C standard, e.g. -std=c11
  -g                         debug info in the intermediate ELF
  -f<flag> / -m<flag>        other compiler flags, passed through
  -h, --help                 show this help

compiler search order (first one whose probe build produces an ELF
x86-64 System V image wins):
  1. --compiler / $FISIX_GCC
  2. clang --target=x86_64-unknown-elf (with -fuse-ld=lld when
     ld.lld is available) - the recommended Windows route
  3. x86_64-elf-gcc
  4. x86_64-linux-gnu-gcc
  5. gcc / x86_64-w64-mingw32-gcc, only if the probe passes

MSVC cl.exe is never used for .fse code: .fse entry points use the
System V calling convention (first argument in RDI), while MSVC
uses the Microsoft x64 convention (first argument in RCX), and MSVC
cannot link the ELF image tools/fse.ld describes. Plain MinGW-w64
gcc is rejected for the same object-format reason (PE/COFF, even
with -mabi=sysv); MinGW is still what builds Flame itself.

examples:
  fisix-gcc.bat apps\\hello.c -o hello.fse
  fisix-gcc.bat apps\\hello.c -o hello.fse --run
  fisix-gcc.py apps/hello.c -o hello.fse -Wextra -O0
"""


class UsageError(Exception):
    pass


class ToolError(Exception):
    """A required external tool is missing or unusable (exit 1)."""


def parse_args(argv):
    """Parse the fisix-gcc command line into an options dict."""
    opts = {
        "sources": [],
        "output": None,
        "run": False,
        "diagnostics_format": "gcc",
        "compiler": None,
        "flame": None,
        "passthrough": [],
    }
    i = 0
    while i < len(argv):
        arg = argv[i]

        def take_value(option):
            nonlocal i
            if i + 1 >= len(argv):
                raise UsageError("%s needs a value" % option)
            i += 1
            return argv[i]

        if arg in ("-h", "--help"):
            opts["help"] = True
        elif arg == "-o":
            opts["output"] = take_value("-o")
        elif arg.startswith("-o") and len(arg) > 2:
            opts["output"] = arg[2:]
        elif arg == "--run":
            opts["run"] = True
        elif arg == "--compiler":
            opts["compiler"] = take_value("--compiler")
        elif arg.startswith("--compiler="):
            opts["compiler"] = arg.split("=", 1)[1]
        elif arg == "--flame":
            opts["flame"] = take_value("--flame")
        elif arg.startswith("--flame="):
            opts["flame"] = arg.split("=", 1)[1]
        elif arg == "--diagnostics-format":
            opts["diagnostics_format"] = take_value("--diagnostics-format")
        elif arg.startswith("--diagnostics-format="):
            opts["diagnostics_format"] = arg.split("=", 1)[1]
        elif arg in ("-I", "-D", "-U"):
            opts["passthrough"].append(arg + take_value(arg))
        elif re.match(r"^-[IDU].+", arg):
            opts["passthrough"].append(arg)
        elif re.match(r"^-O(\d|s|g|fast)?$", arg):
            opts["passthrough"].append(arg)
        elif re.match(r"^-W.+", arg):
            opts["passthrough"].append(arg)
        elif re.match(r"^-std=.+", arg) or arg == "-g" or \
                re.match(r"^-[fm].+", arg):
            opts["passthrough"].append(arg)
        elif arg.startswith("-"):
            raise UsageError("unknown option: %s (see --help)" % arg)
        else:
            opts["sources"].append(arg)
        i += 1

    if opts.get("help"):
        return opts
    if opts["diagnostics_format"] not in ("gcc", "msvc"):
        raise UsageError(
            "--diagnostics-format must be gcc or msvc, got %r"
            % opts["diagnostics_format"])
    if not opts["sources"]:
        raise UsageError("no source file given (see --help)")
    if not opts["output"]:
        raise UsageError("no output file given: use -o <output.fse>")
    return opts


def _is_msvc(path):
    name = Path(path).name.lower()
    return name in ("cl", "cl.exe")


def _compiler_variants(path):
    """Extra flag sets to try for a compiler, best first.

    Each variant is (extra_flags, label). A variant is accepted only
    if its probe build links an ELF x86-64 System V image.
    """
    name = Path(path).name.lower()
    if "clang" in name:
        # -no-pie is part of the shared BASE_FLAGS; clang's ELF
        # target does not consume it and would warn about the unused
        # argument on every build, so silence just that warning.
        quiet = ["-Wno-unused-command-line-argument"]
        variants = []
        if shutil.which("ld.lld") or shutil.which("ld.lld.exe"):
            variants.append((["--target=x86_64-unknown-elf",
                              "-fuse-ld=lld"] + quiet,
                             "clang --target=x86_64-unknown-elf "
                             "-fuse-ld=lld"))
        # Also try without -fuse-ld: a full LLVM install may bundle
        # lld next to clang even when ld.lld is not on PATH, and on
        # Linux clang may drive the system ELF linker directly.
        variants.append((["--target=x86_64-unknown-elf"] + quiet,
                         "clang --target=x86_64-unknown-elf"))
        # Last resort: clang's default target, accepted only if the
        # probe proves it is already ELF/System V (Linux clang).
        variants.append((quiet, "clang (default target)"))
        return variants
    if "mingw" in name:
        # -mabi=sysv fixes the calling convention but not the PE/COFF
        # object format, so this is expected to fail the probe; it is
        # tried so the rejection is verified, not assumed.
        return [(["-mabi=sysv"], "MinGW gcc -mabi=sysv"),
                ([], "MinGW gcc")]
    if name in ("gcc", "gcc.exe", "cc", "cc.exe"):
        # Plain gcc is ELF/System V on Linux but PE/Microsoft-ABI
        # under MinGW on Windows; the probe decides. -mabi=sysv is
        # the MinGW attempt, tried second for the same reason as
        # above.
        return [([], "gcc"), (["-mabi=sysv"], "gcc -mabi=sysv")]
    return [([], Path(path).name)]


def _is_elf_x86_64_sysv(path):
    """True if path is an ELF64 x86-64 image (System V / GNU OSABI)."""
    try:
        with open(path, "rb") as handle:
            header = handle.read(20)
    except OSError:
        return False
    if len(header) < 20 or header[:4] != b"\x7fELF":
        return False  # PE/COFF (MZ...) and everything else lands here
    if header[4] != 2:  # EI_CLASS: 2 = 64-bit
        return False
    if header[7] not in (0, 3):  # EI_OSABI: 0 = System V, 3 = GNU/Linux
        return False
    machine = header[18] | (header[19] << 8)  # e_machine, little-endian
    return machine == 62  # EM_X86_64


def _probe_compiler(path, extra_flags, linker_script, workdir):
    """Compile and link a tiny fse_main; return (ok, reason)."""
    source = Path(workdir) / "fisix_probe.c"
    image = Path(workdir) / "fisix_probe.elf"
    source.write_text("int fse_main(void *api) { return api ? 0 : 1; }\n",
                      encoding="utf-8")
    command = [path] + extra_flags + BASE_FLAGS + [
        "-Wl,-T," + str(linker_script),
        "-o", str(image),
        str(source),
    ]
    try:
        proc = subprocess.run(command, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True)
    except OSError as exc:
        return False, "could not run it (%s)" % exc
    if proc.returncode != 0:
        detail = ""
        for line in (proc.stderr or "").splitlines():
            if line.strip():
                detail = line.strip()
                break
        return False, "probe build failed%s" % (
            ": " + detail[:200] if detail else "")
    if not _is_elf_x86_64_sysv(image):
        return False, ("probe output is not an ELF x86-64 System V image "
                       "(a PE/COFF Windows object cannot become a .fse)")
    return True, ""


def _install_advice(rejections, msvc_found):
    lines = ["fisix-gcc: no suitable compiler found for .fse code.", ""]
    if rejections:
        lines.append("Tried:")
        for label, reason in rejections:
            lines.append("  - %s: %s" % (label, reason))
        lines.append("")
    if msvc_found:
        lines += [
            "MSVC cl.exe cannot compile .fse code:",
            "fse_main receives its fisix_api_t pointer in RDI (System V",
            "AMD64), while MSVC passes the first argument in RCX",
            "(Microsoft x64 ABI), and MSVC cannot link the ELF image",
            "that tools/fse.ld describes. Using it would produce a",
            "program that crashes under FisixOS and Flame.",
            "",
        ]
    lines += [
        "Install one of these, then try again:",
        "  * LLVM clang + lld (recommended on Windows): install LLVM",
        "    (https://releases.llvm.org or: winget install LLVM.LLVM)",
        "    and make sure clang, ld.lld, llvm-objcopy, and llvm-nm",
        "    are on PATH. fisix-gcc drives it as",
        "    clang --target=x86_64-unknown-elf -fuse-ld=lld.",
        "  * An x86_64-elf-gcc or x86_64-linux-gnu-gcc cross compiler",
        "    (with its matching objcopy/nm) on PATH.",
        "",
        "Note: MinGW-w64 gcc (for example via MSYS2:",
        "pacman -S mingw-w64-x86_64-gcc) is not enough on its own for",
        ".fse code. It produces PE/COFF Windows objects; even",
        "-mabi=sysv only changes the calling convention, not the",
        "object format, so it cannot link the ELF .fse image. MinGW",
        "is still the right tool for building Flame itself",
        "(tools/flame/build.bat).",
        "",
        "You can also point fisix-gcc at a specific compiler with",
        "--compiler PATH or the FISIX_GCC environment variable.",
    ]
    return "\n".join(lines)


def find_compiler(explicit, linker_script):
    """Return (compiler_path, extra_flags) for a probe-verified compiler.

    Raises ToolError with actionable install advice when none works.
    An explicitly requested compiler (--compiler / FISIX_GCC) is never
    silently replaced by a different one: if it is missing, is MSVC,
    or fails the probe, that is reported as an error.
    """
    if explicit:
        if _is_msvc(explicit):
            raise ToolError(_install_advice(
                [("%s (requested)" % explicit,
                  "MSVC cannot compile .fse code")],
                msvc_found=True))
        resolved = shutil.which(explicit) or (
            explicit if os.path.isfile(explicit) else None)
        if not resolved:
            raise ToolError(
                "fisix-gcc: compiler not found: %s\n"
                "Check the --compiler path / FISIX_GCC value, or remove "
                "it to let fisix-gcc search PATH (clang with an ELF "
                "target, x86_64-elf-gcc, x86_64-linux-gnu-gcc)."
                % explicit)
        rejections = []
        with tempfile.TemporaryDirectory(prefix="fisix-gcc-probe-") as tmp:
            for extra_flags, label in _compiler_variants(resolved):
                ok, reason = _probe_compiler(resolved, extra_flags,
                                             linker_script, tmp)
                if ok:
                    return resolved, extra_flags
                rejections.append(("%s [%s]" % (explicit, label), reason))
        raise ToolError(_install_advice(rejections, msvc_found=False))

    candidates = ["clang", "x86_64-elf-gcc", "x86_64-linux-gnu-gcc",
                  "gcc", "x86_64-w64-mingw32-gcc"]
    rejections = []
    with tempfile.TemporaryDirectory(prefix="fisix-gcc-probe-") as tmp:
        for name in candidates:
            resolved = shutil.which(name)
            if not resolved:
                rejections.append((name, "not on PATH"))
                continue
            for extra_flags, label in _compiler_variants(resolved):
                ok, reason = _probe_compiler(resolved, extra_flags,
                                             linker_script, tmp)
                if ok:
                    return resolved, extra_flags
                rejections.append((label, reason))
    msvc_found = bool(shutil.which("cl") or shutil.which("cl.exe"))
    raise ToolError(_install_advice(rejections, msvc_found=msvc_found))


def find_objcopy_prefix(compiler_path):
    """Pick the --triple prefix make_fse.py should use for objcopy/nm.

    make_fse.py runs <prefix>objcopy and <prefix>nm, so the prefix
    must name a pair that actually exists: "llvm-" for the LLVM
    tools, the compiler's cross prefix, or "" for plain binutils.
    """
    def pair_exists(prefix):
        return bool(shutil.which(prefix + "objcopy") and
                    shutil.which(prefix + "nm"))

    name = Path(compiler_path).name.lower()
    if "clang" in name and pair_exists("llvm-"):
        return "llvm-"
    for suffix in ("gcc", "gcc.exe"):
        if name.endswith(suffix) and len(name) > len(suffix):
            prefix = name[: -len(suffix)]  # e.g. x86_64-linux-gnu-
            if pair_exists(prefix):
                return prefix
    if pair_exists(""):
        return ""
    if pair_exists("llvm-"):
        return "llvm-"
    raise ToolError(
        "fisix-gcc: objcopy and nm were not found on PATH.\n"
        "make_fse.py needs them to extract the .fse image. Install "
        "the LLVM tools (llvm-objcopy, llvm-nm) alongside clang, or "
        "GNU binutils matching your cross compiler, then try again.")


def find_flame(explicit, tools_dir):
    """Locate the Flame executable for --run, or raise ToolError."""
    if explicit:
        resolved = shutil.which(explicit) or (
            explicit if os.path.isfile(explicit) else None)
        if resolved:
            return resolved
        raise ToolError(
            "fisix-gcc: Flame executable not found: %s\n"
            "Check the --flame path / FISIX_FLAME value." % explicit)
    env_flame = os.environ.get("FISIX_FLAME")
    if env_flame:
        return find_flame(env_flame, tools_dir)
    for candidate in (tools_dir / "flame" / "flame.exe",
                      tools_dir / "flame" / "flame"):
        if candidate.is_file():
            return str(candidate)
    raise ToolError(
        "fisix-gcc: built the .fse, but Flame was not found, so "
        "--run cannot start it.\n"
        "Build Flame first: on Windows run tools\\flame\\build.bat "
        "(MinGW-w64 gcc), on Linux/macOS run tools/flame/build.sh. "
        "Then re-run with --run, or point --flame / FISIX_FLAME at "
        "an existing flame executable.")


def main(argv=None):
    if argv is None:
        argv = sys.argv[1:]
    try:
        opts = parse_args(argv)
    except UsageError as exc:
        print("fisix-gcc: %s" % exc, file=sys.stderr)
        return 2
    if opts.get("help"):
        print(HELP, end="")
        return 0

    tools_dir = Path(__file__).resolve().parent
    osc_dir = tools_dir.parent
    linker_script = tools_dir / "fse.ld"
    make_fse = tools_dir / "make_fse.py"
    boot_include = osc_dir / "boot"
    for needed in (linker_script, make_fse, boot_include):
        if not needed.exists():
            print("fisix-gcc: required FisixOS file is missing: %s\n"
                  "Run fisix-gcc from a complete FisixOS checkout "
                  "(OSC/tools/fisix-gcc.py)." % needed, file=sys.stderr)
            return 1

    for source in opts["sources"]:
        if not os.path.isfile(source):
            print("fisix-gcc: source file not found: %s" % source,
                  file=sys.stderr)
            return 1

    explicit = opts["compiler"] or os.environ.get("FISIX_GCC")
    try:
        compiler, extra_flags = find_compiler(explicit, linker_script)
        triple = find_objcopy_prefix(compiler)
    except ToolError as exc:
        print(str(exc), file=sys.stderr)
        return 1

    output = Path(opts["output"])
    if output.parent and not output.parent.exists():
        output.parent.mkdir(parents=True, exist_ok=True)

    fmt = opts["diagnostics_format"]
    with tempfile.TemporaryDirectory(prefix="fisix-gcc-") as tmp:
        elf_path = Path(tmp) / (output.name + ".elf")
        command = [compiler] + extra_flags + BASE_FLAGS + [
            "-I" + str(boot_include),
        ] + opts["passthrough"] + [
            "-Wl,-T," + str(linker_script),
            "-o", str(elf_path),
        ] + opts["sources"]
        proc = subprocess.run(command, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True)
        if proc.stdout:
            sys.stdout.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(convert_diagnostics(proc.stderr, fmt))
        if proc.returncode != 0:
            return proc.returncode if proc.returncode > 0 else 1

        make_command = [sys.executable, str(make_fse),
                        "--triple", triple, str(elf_path), str(output)]
        proc = subprocess.run(make_command, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True)
        if proc.stdout:
            sys.stdout.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(convert_diagnostics(proc.stderr, fmt))
        if proc.returncode != 0:
            return proc.returncode if proc.returncode > 0 else 1

    if opts["run"]:
        try:
            flame = find_flame(opts["flame"], tools_dir)
        except ToolError as exc:
            print(str(exc), file=sys.stderr)
            return 1
        # Inherit stdout/stderr so Flame behaves exactly as if it had
        # been started directly; its exit code is the .fse exit code.
        # Flush first so the build output above is not reordered
        # after Flame's output when stdout is a pipe.
        sys.stdout.flush()
        sys.stderr.flush()
        proc = subprocess.run([flame, str(output)])
        return proc.returncode if proc.returncode >= 0 else 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
