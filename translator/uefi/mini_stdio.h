#ifndef FX_UEFI_MINI_STDIO_H
#define FX_UEFI_MINI_STDIO_H
/* Hook used by the mini fputs: set by uefi_main to the ConOut printer. */
extern void (*mini_puts_hook)(const char *s);
#endif
