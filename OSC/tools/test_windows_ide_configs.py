#!/usr/bin/env python3
"""Host tests for the Windows compile tool + IDE integrations.

Run: python3 OSC/tools/test_windows_ide_configs.py
Validates config files only; it does not prove a real Windows,
VS Code, Antigravity, or Visual Studio run.
"""
import importlib.util
import json
import os
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
OSC = TOOLS.parent
ROOT = OSC.parent
FAILURES = []
CHECKS = 0


def check(name, cond, detail=""):
    global CHECKS
    CHECKS += 1
    if cond:
        print(f"ok {CHECKS} - {name}")
    else:
        print(f"FAIL {CHECKS} - {name} {detail}")
        FAILURES.append(name)


def strip_jsonc(text):
    out, i, in_str = [], 0, False
    while i < len(text):
        c = text[i]
        if in_str:
            out.append(c)
            if c == "\\" and i + 1 < len(text):
                out.append(text[i + 1]); i += 2; continue
            if c == '"':
                in_str = False
            i += 1; continue
        if c == '"':
            in_str = True; out.append(c); i += 1; continue
        if text.startswith("//", i):
            while i < len(text) and text[i] != "\n":
                i += 1
            continue
        if text.startswith("/*", i):
            end = text.find("*/", i)
            i = len(text) if end < 0 else end + 2
            continue
        out.append(c); i += 1
    return re.sub(r",(\s*[}\]])", r"\1", "".join(out))


def load_jsonc(path):
    return json.loads(strip_jsonc(path.read_text(encoding="utf-8")))


def main():
    vscode = ROOT / ".vscode"
    for name in ("tasks.json", "launch.json", "c_cpp_properties.json",
                 "fisix.code-snippets", "extensions.json", "settings.json"):
        p = vscode / name
        try:
            data = load_jsonc(p)
            check(f".vscode/{name} parses", isinstance(data, dict))
        except Exception as e:  # noqa: BLE001
            check(f".vscode/{name} parses", False, str(e))
            data = {}
        if name == "tasks.json":
            tasks = data.get("tasks", [])
            labels = [t.get("label") for t in tasks]
            check("default build task exists",
                  any(t.get("group", {}).get("kind") == "build" and
                      t.get("group", {}).get("isDefault") for t in tasks))
            blob = json.dumps(data)
            check("tasks reference fisix-gcc.bat", "fisix-gcc.bat" in blob)
            check("tasks reference fisix-gcc.py", "fisix-gcc.py" in blob)
            check("tasks have problemMatcher", "problemMatcher" in blob)
        if name == "launch.json":
            cfgs = data.get("configurations", [])
            check("launch has preLaunchTask matching a task",
                  bool(cfgs) and cfgs[0].get("preLaunchTask") in labels)
            check("launch does not use cppvsdbg",
                  "cppvsdbg" not in json.dumps(data))
        if name == "c_cpp_properties.json":
            blob = json.dumps(data)
            check("IntelliSense is not MSVC mode",
                  "msvc" not in blob.lower().split("intellisensemode")[-1][:40])
            check("include path has OSC/boot", "OSC" in blob and "boot" in blob)

    for rel in ("OSC/tools/fisix-gcc.py", "OSC/tools/fisix-gcc.bat",
                "OSC/tools/fisix-gcc.ps1", "OSC/tools/fse.ld",
                "OSC/tools/make_fse.py", "OSC/boot/fse.h",
                "OSC/apps/hello.c", "OSC/tools/flame/build.bat",
                "OSC/docs/WINDOWS-COMPILE-TOOL.md",
                ".agents/rules/fisixos.md"):
        check(f"exists {rel}", (ROOT / rel).is_file())

    vs = TOOLS / "visual-studio"
    for name in ("FisixHello.vcxproj", "FisixHello.vcxproj.filters",
                 "fisix.props", "fisix.targets"):
        try:
            ET.parse(vs / name)
            check(f"visual-studio/{name} XML well-formed", True)
        except Exception as e:  # noqa: BLE001
            check(f"visual-studio/{name} XML well-formed", False, str(e))
    check("FisixOS.sln exists", (vs / "FisixOS.sln").is_file())
    proj = (vs / "FisixHello.vcxproj").read_text(encoding="utf-8", errors="replace")
    check("vcxproj is Makefile type", "Makefile" in proj)
    check("vcxproj uses msvc diagnostics", "--diagnostics-format=msvc" in proj)
    check("vcxproj has no ClCompile item", "<ClCompile" not in proj)
    check("vcxproj warns cl.exe must not compile .fse",
          "cl.exe" in proj and "RCX" in proj)

    # Diagnostics formatter from the core tool.
    spec = importlib.util.spec_from_file_location(
        "fisix_gcc", TOOLS / "fisix-gcc.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    sample = "apps/hello.c:12:5: error: undeclared thing\n"
    out = mod.convert_diagnostics(sample, "msvc")
    check("diagnostics gcc->msvc",
          out == "apps/hello.c(12,5): error FISIX1001: undeclared thing\n",
          repr(out))
    check("diagnostics gcc passthrough",
          mod.convert_diagnostics(sample, "gcc") == sample)
    win = r"C:\repo\OSC\apps\hello.c:3:1: warning: unused" + "\n"
    check("diagnostics windows path",
          mod.convert_diagnostics(win, "msvc").startswith(
              r"C:\repo\OSC\apps\hello.c(3,1): warning FISIX1002:"))

    r = subprocess.run([sys.executable, str(TOOLS / "fisix-gcc.py"), "--help"],
                       capture_output=True, text=True)
    check("fisix-gcc.py --help exit 0", r.returncode == 0)
    env = dict(os.environ, FISIX_GCC="/nonexistent/fisix-no-compiler")
    r = subprocess.run([sys.executable, str(TOOLS / "fisix-gcc.py"),
                        str(OSC / "apps" / "hello.c"), "-o",
                        str(TOOLS / "should-not-exist.fse")],
                       capture_output=True, text=True, env=env)
    check("missing compiler fails clearly",
          r.returncode != 0 and "compiler" in (r.stdout + r.stderr).lower())
    r = subprocess.run([sys.executable, str(TOOLS / "fisix-gcc.py"),
                        "--compiler", "cl.exe",
                        str(OSC / "apps" / "hello.c"), "-o",
                        str(TOOLS / "should-not-exist.fse")],
                       capture_output=True, text=True)
    check("MSVC cl.exe refused with ABI explanation",
          r.returncode != 0 and "RCX" in (r.stdout + r.stderr))

    docs = (OSC / "docs" / "WINDOWS-COMPILE-TOOL.md").read_text(
        encoding="utf-8", errors="replace")
    check("docs state no Visual Studio 2024",
          "2024" in docs and "2026" in docs)
    check("docs name all three IDEs",
          all(s in docs for s in ("VS Code", "Antigravity", "Visual Studio")))

    print(f"{CHECKS - len(FAILURES)}/{CHECKS} checks passed")
    return 1 if FAILURES else 0


if __name__ == "__main__":
    raise SystemExit(main())
