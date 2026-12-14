@echo off
REM fisix-gcc.bat - build FisixOS .fse programs from Windows cmd.
REM
REM Native Windows entry point: no sh and no WSL required. This
REM wrapper finds Python (py -3, then python, then python3) and
REM forwards every argument to fisix-gcc.py next to this file,
REM which locates a suitable compiler (clang with an ELF/System V
REM target, x86_64-elf-gcc, or x86_64-linux-gnu-gcc - never MSVC
REM cl.exe, see fisix-gcc.py --help for why) and builds the .fse.
REM
REM Usage: tools\fisix-gcc.bat apps\hello.c -o hello.fse [--run]
setlocal

if not exist "%~dp0fisix-gcc.py" (
  echo fisix-gcc: fisix-gcc.py was not found next to fisix-gcc.bat. 1>&2
  echo Run this from a complete FisixOS checkout ^(OSC\tools\^). 1>&2
  exit /b 1
)

where py >nul 2>nul
if not errorlevel 1 goto run_py
where python >nul 2>nul
if not errorlevel 1 goto run_python
where python3 >nul 2>nul
if not errorlevel 1 goto run_python3

echo fisix-gcc: Python was not found on PATH. 1>&2
echo Install Python from https://www.python.org/downloads/ and tick 1>&2
echo "Add python.exe to PATH" ^(that also installs the py launcher^), 1>&2
echo then open a new cmd window and try again. 1>&2
exit /b 9009

:run_py
py -3 "%~dp0fisix-gcc.py" %*
exit /b %ERRORLEVEL%

:run_python
python "%~dp0fisix-gcc.py" %*
exit /b %ERRORLEVEL%

:run_python3
python3 "%~dp0fisix-gcc.py" %*
exit /b %ERRORLEVEL%
