#include "ps2kbd.h"
#include "gui.h"
#include <stdint.h>
static int g_present = 0;
static void outb(uint16_t port, uint8_t v) { __asm__ volatile ("outb %0, %1" : : "a"(v), "Nd"(port)); }
static uint8_t inb(uint16_t port) { uint8_t v; __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static int wait_input_empty(void) { uint32_t t = 100000; while (t--) { if ((inb(0x64) & 0x02) == 0) return 1; } return 0; }
static int wait_output_full(void) { uint32_t t = 100000; while (t--) { if (inb(0x64) & 0x01) return 1; } return 0; }
int ps2kbd_init(void)
{
    uint8_t r;
    g_present = 0;
    gui_debug_line("PS2 DISABLE START");
    if (!wait_input_empty()) { gui_debug_line("PS2 DISABLE FAIL"); return 0; }
    outb(0x64, 0xAD); /* disable port 1 */
    if (!wait_input_empty()) return 0;
    outb(0x64, 0xA7); /* disable port 2 */
    /* 2026-10-30 bare-metal hang fix: the old flush was
     * unbounded - "while (output full) read 0x60". On the
     * Latitude 5420, generic_boot stops here (see photo:
     * last stage GENERIC BOOT, which calls this via
     * generic_input_init), because the output buffer
     * never clears on that controller - reading 0x60
     * does not clear the status bit, or new bytes keep
     * arriving. Same bug as gui_mouse_init before it.
     * Flush at most 32 bytes, then move on: the self-test
     * below (0xAA -> 0x55) is the real presence check,
     * not a perfectly empty buffer. */
    gui_debug_line("PS2 FLUSH 32 MAX");
    { int drain = 0; while ((inb(0x64) & 0x01) && drain++ < 32) (void)inb(0x60); }
    gui_debug_line("PS2 FLUSH DONE");
    if (!wait_input_empty()) return 0;
    gui_debug_line("PS2 SELFTEST START");
    outb(0x64, 0xAA); /* controller self-test */
    if (!wait_output_full()) { gui_debug_line("PS2 SELFTEST TIMEOUT"); return 0; }
    r = inb(0x60);
    if (r != 0x55) { gui_debug_line("PS2 SELFTEST BAD"); return 0; }
    gui_debug_line("PS2 SELFTEST OK");
    if (!wait_input_empty()) return 0;
    outb(0x64, 0xAE); /* enable port 1 */
    gui_debug_line("PS2 ENABLE DONE");
    g_present = 1;
    return 1;
}
int ps2kbd_present(void) { return g_present; }
