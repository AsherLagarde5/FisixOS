#ifndef FISIX_OS_INSTALL_H
#define FISIX_OS_INSTALL_H
/* In-OS image installer (2026-12-14): same prebuilt-image
 * installer as the bootloader, shared install_image core.
 * Writes INSTALL.IMG (whole disk) or PARTITION.IMG (single
 * partition) found under \FISIXOS\ on an ESP of the NVMe disk,
 * verified by SHA-256 in RAM before any target is touched.
 * Never copies the running OS. NVMe only in v1 (no AHCI
 * driver in tree); refuses the running partition and ESPs.
 * Commands (GUI terminal):
 *   install                      list partitions + usage
 *   install partition <n> ERASE-PARTITION
 *   install disk ERASE           (whole NVMe disk; refused
 *                                 while running from it unless
 *                                 no FisixOS partition found)
 * Optional first-boot BootOrder change is bootloader-only in
 * v1; the ESP assignment (\EFI\FisixOS\BOOTX64.EFI +
 * FISIXOS.JSON) is done here for partition mode. */
void os_install_command(const char *line);
void os_install_set_runtime_services(void *runtime_services);
#endif
