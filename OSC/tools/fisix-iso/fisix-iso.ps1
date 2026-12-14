# fisix-iso - add a "install with FisixOS bootloader instead of GRUB"
# option to a Debian / Ubuntu Server ISO. Plain PowerShell, no WSL.
#
#   .\fisix-iso.ps1 modify debian.iso
#   .\fisix-iso.ps1 modify ubuntu-server.iso -o out.iso --first-boot
#   .\fisix-iso.ps1 inspect image.iso
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$py = $null
if (Get-Command py -ErrorAction SilentlyContinue) { $py = @('py', '-3') }
elseif (Get-Command python -ErrorAction SilentlyContinue) { $py = @('python') }
if (-not $py) {
    Write-Host 'fisix-iso: Python 3 not found. Install it from https://www.python.org or the Microsoft Store, then try again.'
    exit 1
}
$script = Join-Path $here 'fisix_iso.py'
if ($args.Count -eq 0) {
    & $py[0] @($py[1..($py.Count - 1)] + @($script, '--help'))
    exit $LASTEXITCODE
}
# Drag-and-drop / bare .iso path means "modify".
if ($args.Count -eq 1 -and $args[0] -match '\.iso$') {
    & $py[0] @($py[1..($py.Count - 1)] + @($script, 'modify', $args[0]))
    exit $LASTEXITCODE
}
& $py[0] @($py[1..($py.Count - 1)] + @($script) + $args)
exit $LASTEXITCODE
