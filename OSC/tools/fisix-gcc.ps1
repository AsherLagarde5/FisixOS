# fisix-gcc.ps1 - build FisixOS .fse programs from Windows PowerShell.
#
# Native Windows entry point: no sh and no WSL required. This wrapper
# finds Python (py -3, then python, then python3) and forwards every
# argument to fisix-gcc.py next to this file, which locates a
# suitable compiler (clang with an ELF/System V target,
# x86_64-elf-gcc, or x86_64-linux-gnu-gcc - never MSVC cl.exe, see
# fisix-gcc.py --help for why) and builds the .fse.
#
# Usage: .\tools\fisix-gcc.ps1 apps\hello.c -o hello.fse --run
#
# If PowerShell refuses to run this script, allow local scripts for
# your user account once:
#   Set-ExecutionPolicy -Scope CurrentUser RemoteSigned

$ErrorActionPreference = 'Continue'
# PowerShell 7.4+ can turn a native command's nonzero exit code into
# a terminating error; fisix-gcc.py exit codes must pass through
# untouched instead.
if (Get-Variable -Name PSNativeCommandUseErrorActionPreference -ErrorAction SilentlyContinue) {
    $PSNativeCommandUseErrorActionPreference = $false
}

$core = Join-Path $PSScriptRoot 'fisix-gcc.py'
if (-not (Test-Path -LiteralPath $core)) {
    [Console]::Error.WriteLine('fisix-gcc: fisix-gcc.py was not found next to fisix-gcc.ps1.')
    [Console]::Error.WriteLine('Run this from a complete FisixOS checkout (OSC\tools\).')
    exit 1
}

$python = $null
$pythonArgs = @()
foreach ($candidate in @('py', 'python', 'python3')) {
    if (Get-Command $candidate -ErrorAction SilentlyContinue) {
        $python = $candidate
        if ($candidate -eq 'py') { $pythonArgs = @('-3') }
        break
    }
}

if (-not $python) {
    [Console]::Error.WriteLine('fisix-gcc: Python was not found on PATH.')
    [Console]::Error.WriteLine('Install Python from https://www.python.org/downloads/ and tick')
    [Console]::Error.WriteLine('"Add python.exe to PATH" (that also installs the py launcher),')
    [Console]::Error.WriteLine('then open a new PowerShell window and try again.')
    exit 9009
}

& $python @pythonArgs $core @args
exit $LASTEXITCODE
