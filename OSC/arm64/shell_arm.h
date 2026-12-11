#ifndef SHELL_ARM_H
#define SHELL_ARM_H
/* Tiny serial shell over the PL011 UART. Runs after boot; this is
 * the ARM64 equivalent of the x86 kernel's serial debug + GUI
 * loop, minus the GUI (no framebuffer driver yet on ARM64). */
void shell_arm_run(void);
#endif
