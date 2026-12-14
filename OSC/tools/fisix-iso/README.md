# fisix-iso

Windows host tool that modifies a Debian or Ubuntu Server installer
ISO so its setup offers installing the FisixOS bootloader instead of
GRUB.

```bat
fisix-iso.bat modify debian-13.1.0-amd64-netinst.iso
fisix-iso.bat modify ubuntu-24.04.3-live-server-amd64.iso --first-boot
fisix-iso.bat inspect image.iso
```

Drag-and-drop an `.iso` onto `fisix-iso.bat` to modify it. Full
documentation: `OSC/docs/WINDOWS-ISO-TOOL.md`. Host tests:
`python3 test_fisix_iso.py`.
