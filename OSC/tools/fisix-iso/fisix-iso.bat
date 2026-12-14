@echo off
rem fisix-iso - add a "install with FisixOS bootloader instead of GRUB"
rem option to a Debian / Ubuntu Server ISO. Plain cmd.exe, no WSL.
rem
rem   fisix-iso modify debian.iso
rem   fisix-iso modify ubuntu-server.iso -o out.iso --first-boot
rem   fisix-iso inspect image.iso
rem
rem Drag-and-drop: drop an .iso onto this file and it runs "modify".
setlocal
set "HERE=%~dp0"
set "PY="
where py >nul 2>nul && set "PY=py -3"
if not defined PY where python >nul 2>nul && set "PY=python"
if not defined PY (
  echo fisix-iso: Python 3 not found. Install it from https://www.python.org
  echo or the Microsoft Store, then try again.
  pause
  exit /b 1
)
if "%~1"=="" (
  %PY% "%HERE%fisix_iso.py" --help
  pause
  exit /b 0
)
rem Drag-and-drop passes a bare .iso path as the only argument.
if /i "%~x1"==".iso" if "%~2"=="" (
  %PY% "%HERE%fisix_iso.py" modify "%~1"
  pause
  exit /b %ERRORLEVEL%
)
%PY% "%HERE%fisix_iso.py" %*
exit /b %ERRORLEVEL%
