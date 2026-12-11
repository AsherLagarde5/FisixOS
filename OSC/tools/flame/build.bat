@echo off
REM Build Flame on Windows with MinGW-w64 gcc.
REM MSVC will NOT work: .fse code uses the System V calling
REM convention, and only MinGW gcc understands __attribute__((sysv_abi)).
REM Install MinGW-w64 (e.g. via MSYS2: pacman -S mingw-w64-x86_64-gcc),
REM then run this from a MinGW terminal, or from cmd with gcc on PATH.
setlocal
gcc -O2 -Wall -Wextra -o flame.exe src\flame.c
if errorlevel 1 (
  echo Flame build failed. Is MinGW-w64 gcc on your PATH?
  exit /b 1
)
dir flame.exe
flame.exe --help
