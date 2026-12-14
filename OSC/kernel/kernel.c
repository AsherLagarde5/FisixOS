#include <stdint.h>
#include "boot_info.h"
#include "drivers/os_install.h"
#include "cpu.h"
#include "drivers/memory.h"
#include "drivers/acpi.h"
#include "drivers/system/pic.h"
#include "drivers/system/idt.h"
#include "drivers/pci.h"
#include "drivers/touchscreen.h"
#include "drivers/smbios.h"
#include "drivers/nvme.h"
#include "drivers/ntfs_kernel.h"
#include "drivers/xhci.h"
#include "drivers/ps2kbd.h"
#include "drivers/apic.h"
#include "drivers/latitude5420.h"
#include "drivers/wwan.h"
#include "drivers/generic.h"
#include "drivers/audio.h"
#include "drivers/e1000.h"
#include "drivers/net.h"
#include "drivers/syscall.h"
#include "drivers/proc.h"
#include "drivers/ring3.h"
#include "lib/fisix_heap.h"
#include "lib/fisix_libc.h"
#include "drivers/dex.h"
#include "drivers/gui.h"
#include "drivers/lvgl_port.h"
#include "drivers/lvgl_win8.h"
#include "drivers/lvgl_rebound.h"
#include "drivers/generic_boot.h"
#include "drivers/i2c_hid.h"
#include "drivers/amd.h"
#include "drivers/lvgl_gaming.h"
#include "drivers/gaming_mode.h"
#ifdef FISIX_LBAE
#include "drivers/lbae.h"
#endif

/* Serial debug output on COM1 (0x3F8), for early kernel bring-up. */
static void debug_outb(uint16_t port, uint8_t value) {
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static void debug_print(const char *s) {
    while (s && *s) {
        /* Wait for transmitter holding register to be empty (LSR bit 5),
           but give up instead of hanging forever if there is no COM1. */
        uint8_t lsr = 0;
        uint32_t timeout = 100000;
        do {
            __asm__ volatile ("inb %1, %0" : "=a"(lsr) : "Nd"((uint16_t)(0x3F8 + 5)));
            if (timeout-- == 0) {
                return;
            }
        } while ((lsr & 0x20) == 0);
        debug_outb(0x3F8, (uint8_t)*s);
        s++;
    }
}

static void debug_print_u64(uint64_t value) {
    char buf[21];
    int i = 20;
    buf[i] = '\0';
    if (value == 0) {
        debug_print("0");
        return;
    }
    while (value > 0 && i > 0) {
        buf[--i] = (char)('0' + (value % 10));
        value /= 10;
    }
    debug_print(&buf[i]);
}

static void debug_print_u32(uint32_t value) {
    debug_print_u64(value);
}

static void debug_print_hex16(uint16_t value) {
    const char *digits = "0123456789ABCDEF";
    char buf[7];
    buf[0] = '0'; buf[1] = 'x';
    buf[2] = digits[(value >> 12) & 0xF];
    buf[3] = digits[(value >> 8) & 0xF];
    buf[4] = digits[(value >> 4) & 0xF];
    buf[5] = digits[value & 0xF];
    buf[6] = '\0';
    debug_print(buf);
}

static void debug_print_hex32(uint32_t value) {
    const char *digits = "0123456789ABCDEF";
    char buf[11];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 8; i++) buf[2 + i] = digits[(value >> (28 - 4 * i)) & 0xF];
    buf[10] = '\0';
    debug_print(buf);
}

static void debug_init_serial(void) {
    /* Disable interrupts */
    debug_outb(0x3F8 + 1, 0x00);

    /* Enable DLAB */
    debug_outb(0x3F8 + 3, 0x80);

    /* Set baud divisor to 3 -> 38400 baud */
    debug_outb(0x3F8 + 0, 0x03);
    debug_outb(0x3F8 + 1, 0x00);

    /* 8 bits, no parity, one stop */
    debug_outb(0x3F8 + 3, 0x03);

    /* Enable FIFO, clear, 14-byte threshold */
    debug_outb(0x3F8 + 2, 0xC7);

    /* IRQs enabled, RTS/DSR set */
    debug_outb(0x3F8 + 4, 0x0B);
}

/* --- MWAHAHAHA IM A DINOSAUR --- */

static int g_hid_ready = 0;
static amd_zseries_chip_t g_zchip = AMD_Z_NONE;
static int g_i2c_ready = 0;
/* On-screen stage debug, 2026-10-30: serial debug is invisible on
 * a laptop with no serial capture, so a hang between "gui" and
 * the GUI drawing just looks stuck. If a GOP framebuffer is
 * present, kernel_startup draws each stage name to it as it
 * starts that stage. The last line on screen is the stage that
 * started and never finished - report that line. If the screen
 * fills, it wraps to the top and clears, so the last stage is
 * always near the top. Also mirrored to serial. */
static void fb_stage(const char *s)
{
    debug_print("[FisixOS] STAGE: ");
    debug_print(s);
    debug_print("\n");
    if (gui_is_ready()) gui_debug_line(s);
}
void kernel_startup(const kernel_boot_info_t *boot_info)
{
    __asm__ volatile ("cli");

    debug_init_serial();
    debug_print("[FisixOS] Serial initialized\n");

    if (!boot_info) {
        debug_print("[FisixOS] ERROR: boot_info is NULL! Halting.\n");
        goto halt;
    }

    debug_print("[FisixOS] Boot info OK\n");

    /* Early GUI init, for on-screen stages only: this just points
     * the GUI at the GOP framebuffer and clears it. The real GUI
     * draw at the end re-inits and redraws over this, so the look
     * is unchanged if boot reaches the GUI. If boot hangs before
     * that, the stage lines stay on screen. */
    if (boot_info->framebuffer_base) {
        gui_init(boot_info->framebuffer_base, boot_info->framebuffer_width, boot_info->framebuffer_height, boot_info->framebuffer_pitch);
        gui_debug_clear();
        gui_debug_text(32, 12, "FISIXOS BOOT DEBUG - LAST LINE = STUCK STAGE");
    }
    fb_stage("KERNEL START");

    /* Checkpoint 1: Memory bytes */
    debug_print("[FisixOS] memory_bytes = ");
    debug_print_u64(boot_info->memory_bytes);
    debug_print("\n");

    memory_set_total_bytes(boot_info->memory_bytes);
    debug_print("[FisixOS] memory_set_total_bytes OK\n");

    acpi_set_rsdp(boot_info->rsdp);
    os_install_set_runtime_services(boot_info->runtime_services);
    debug_print("[FisixOS] acpi_set_rsdp OK, acpi_available = ");
    debug_print_u32((uint32_t)acpi_is_available());
    debug_print("\n");

    /* Checkpoint 2: memory_init */
    fb_stage("MEMORY INIT");
    debug_print("[FisixOS] Calling memory_init...\n");
    memory_init();
    debug_print("[FisixOS] memory_init OK\n");

    /* Checkpoint 3: acpi_init */
    fb_stage("ACPI INIT");
    debug_print("[FisixOS] Calling acpi_init...\n");
    acpi_init();
    debug_print("[FisixOS] acpi_init OK\n");

    /* Checkpoint 4: cpu_init + pic_disable */
    debug_print("[FisixOS] Calling cpu_init...\n");
    cpu_init();
    {
        cpu_info_t cpu;
        if (cpu_get_info(&cpu)) {
            debug_print("[FisixOS] cpu vendor = ");
            debug_print_u32(cpu.vendor);
            debug_print(", family = ");
            debug_print_u32(cpu.family);
            debug_print(", model = ");
            debug_print_u32(cpu.model);
            debug_print(", stepping = ");
            debug_print_u32(cpu.stepping);
            debug_print("\n");
        } else {
            debug_print("[FisixOS] cpu_get_info failed\n");
        }
    }
    debug_print("[FisixOS] cpu_init OK\n");

    debug_print("[FisixOS] Disabling PIC...\n");
    pic_disable();
    debug_print("[FisixOS] PIC disabled\n");

    /* Generic-driver boot pass (Windows Basic Driver equivalent).
       Order: 1) generic detection here, first, so any PC can boot;
       2) specific drivers below (Latitude, NVMe, xHCI, e1000, AMD)
       as optimizations on top; 3) UEFI firmware fallback (GOP,
       ESP/FAT, serial text) if both fail. Non-essential failures
       (network, audio) never halt boot. This block only detects
       + PS/2; it does NOT re-init NVMe/xHCI/e1000. */
    {
        generic_boot_t gb;
        fb_stage("GENERIC BOOT");
        generic_boot_init(boot_info->framebuffer_base, boot_info->framebuffer_width,
                          boot_info->framebuffer_height, boot_info->framebuffer_pitch, &gb,
                          boot_info->no_wifi ? 1 : 0);
        if (boot_info->ram_mode) fb_stage("RAM MODE - REMOVE DRIVE OK");
        debug_print("[FisixOS] generic: display mode=");
        debug_print_u32((uint32_t)gb.display.mode);
        debug_print(" storage=");
        debug_print(generic_storage_kind_name(gb.storage.kind));
        debug_print(" input_ps2=");
        debug_print_u32((uint32_t)gb.input.ps2);
        debug_print(" net_found=");
        debug_print_u32((uint32_t)gb.network.found);
        debug_print(" audio_hda=");
        debug_print_u32((uint32_t)gb.audio.hda_found);
        debug_print(" cpu_vendor=");
        debug_print_u32((uint32_t)gb.cpu.vendor);
        debug_print(" pci_count=");
        debug_print_u32((uint32_t)gb.chipset.pci_count);
        debug_print(" wifi_found=");
        debug_print_u32((uint32_t)gb.wifi.found);
        debug_print(" wifi_status=");
        debug_print(generic_wifi_status_name(gb.wifi.status));
        debug_print(" wifi_cnvi_hint=");
        debug_print_u32((uint32_t)gb.wifi.cnvi_hint);
        debug_print(" usb_controller=");
        debug_print_u32((uint32_t)gb.usb.controller_present);
        debug_print(" essential_ok=");
        debug_print_u32((uint32_t)gb.essential_ok);
        debug_print(" (generic first, specific drivers next, UEFI fallback last)\n");
    }

    /* Checkpoint 5: ring-3 bring-up (GDT/TSS, page tables,
       SYSCALL MSRs) BEFORE the IDT, so the IDT gates take the
       new kernel CS (0x08). If it fails, the kernel still
       boots; deb_run() refuses Linux ELFs honestly. */
    fb_stage("RING3 INIT");
    debug_print("[FisixOS] Calling ring3_init...\n");
    if (ring3_init(boot_info) == 0)
        debug_print("[FisixOS] ring3_init OK\n");
    else
        debug_print("[FisixOS] ring3_init FAILED (ring-3 unavailable)\n");

    /* Kernel heap: backed by the ring-3 frame allocator, so it
       only exists when ring3_init succeeded. The self-check
       allocates a small block and a near-page block (which
       forces the heap to grab a second page), writes patterns,
       verifies them, frees both, and checks the free list.
       A failed init or self-check is reported, not fatal: the
       kernel keeps booting on static state alone. */
    if (ring3_ready()) {
        if (fisix_heap_init_kernel() == 0) {
            char *h1 = (char *)fisix_malloc(64);
            char *h2 = (char *)fisix_malloc(4000);
            int heap_ok = 0;
            debug_print("[FisixOS] heap init OK, ");
            debug_print_u64(fisix_heap_bytes_total());
            debug_print(" bytes\n");
            if (h1 && h2) {
                fisix_memset(h1, 0xA5, 64);
                fisix_memset(h2, 0x5A, 4000);
                heap_ok = (h1[0] == (char)0xA5) &&
                          (h1[63] == (char)0xA5) &&
                          (h2[0] == (char)0x5A) &&
                          (h2[3999] == (char)0x5A) &&
                          (fisix_heap_check() == 0);
            }
            if (h1) fisix_free(h1);
            if (h2) fisix_free(h2);
            if (heap_ok)
                debug_print("[FisixOS] heap self-check OK\n");
            else
                debug_print("[FisixOS] heap self-check FAILED\n");
        } else {
            debug_print("[FisixOS] heap init FAILED\n");
        }
    }

    /* Checkpoint 5: IDT */
    fb_stage("IDT INIT");
    debug_print("[FisixOS] Calling idt_init...\n");
    idt_init();
    debug_print("[FisixOS] idt_init OK\n");
    syscall_init();
    if (syscall_selftest()) debug_print("[FisixOS] syscall int 0x80 OK (write, ring 0)\n");
    else debug_print("[FisixOS] syscall int 0x80 SELFTEST FAILED\n");
    if (ring3_ready()) {
        ring3_install_fault_gates();
        debug_print("[FisixOS] ring-3 fault gates installed\n");
        /* Boot self-test: runs the embedded static Linux hello
           in ring 3 and checks its exact output on serial.
           A failure is reported, not fatal: boot continues. */
        ring3_selftest();
    }
    /* DEX self-test: runs every embedded Android test APK's
       LAUNCHER activity in the mini-ART and reports the
       TextView text on serial. Independent of ring-3: the
       mini-ART is a plain interpreter, not a process. A
       failure is reported, not fatal: boot continues. */
    dex_selftest(debug_print);
    (void)proc_run_fse;

    /* Wi-Fi / network, step 1 only: DETECT, do not claim to connect.
       FisixOS has no Wi-Fi driver, no 802.11 stack, no WPA, no DHCP and
       no TCP/IP yet. A modern Wi-Fi card (e.g. Intel AX201) needs
       firmware loading, 802.11 management, WPA2, DHCP and IP, which is
       a large driver project, not a one-line fix. What this does is
       find a PCI network controller, if one exists, and report it, so
       a future driver knows exactly what hardware it has to talk to.
       Subclass 0x00 = Ethernet, 0x80 and others are often wireless /
       other network controllers, depending on the vendor. */
    fb_stage("PCI NET DETECT");
    debug_print("[FisixOS] Calling pci network detection...\n");
    {
        pci_device_t net;
        if (pci_find_device_class(PCI_CLASS_NETWORK, &net)) {
            debug_print("[FisixOS] network: PCI network controller found, bus = ");
            debug_print_u32(net.bus);
            debug_print(", device = ");
            debug_print_u32(net.device);
            debug_print(", function = ");
            debug_print_u32(net.function);
            debug_print(", vendor = ");
            debug_print_hex16(net.vendor_id);
            debug_print(", device_id = ");
            debug_print_hex16(net.device_id);
            debug_print(", subclass = ");
            debug_print_u32(net.subclass);
            debug_print(", prog_if = ");
            debug_print_u32(net.prog_if);
            debug_print("\n");
            debug_print("[FisixOS] network: detection only, Wi-Fi/Ethernet connection NOT implemented yet\n");
        } else {
            debug_print("[FisixOS] network: no PCI network controller found\n");
        }
    }

    /* Driver pack v1: Intel Tiger Lake / Iris Xe / touch / BIOS info.
       Intel's Linux graphics drivers (i915, Xe) ARE open source (GPL,
       Linux kernel + Mesa), but they are a huge Linux DRM stack that
       needs GEM, interrupts, display pipelines and binary GuC/HuC
       firmware - they cannot be dropped into FisixOS. What FisixOS
       gets here is native, testable first steps for this hardware:
       CPU brand + Tiger Lake detection, PCI display detection with
       BARs, the UEFI GOP framebuffer the loader found, SMBIOS BIOS
       info, and the correct touch model (HID over I2C, not panel). */
    debug_print("[FisixOS] driver: cpu brand = ");
    debug_print(cpu_brand());
    debug_print("\n");
    if (cpu_is_tiger_lake()) {
        debug_print("[FisixOS] driver: Tiger Lake detected (family 6, model 140) - 11th Gen, e.g. i5-1145G7, Iris Xe GT2\n");
    } else {
        debug_print("[FisixOS] driver: not Tiger Lake (family/model above); Tiger Lake check is family 6, model 140\n");
    }
    {
        /* AMD / Ryzen Z-series handheld detection (2026-12-14).
           FisixOS's first Z-series build; host/QEMU-tested only,
           not bare-metal verified. Detection only: display via
           GOP, storage via generic NVMe, input via USB HID
           touch/gamepad + I2C HID, no Intel-only assumption is
           required on this path (e1000 is vendor-gated, the
           Latitude check is detection-only, PS/2 probe is
           skipped on Z handhelds below). */
        amd_cpu_info_t acpu;
        amd_gpu_info_t agpu;
        if (amd_cpu_detect(&acpu)) {
            const amd_zseries_profile_t *prof;
            g_zchip = acpu.zseries;
            prof = amd_zseries_profile(g_zchip);
            debug_print("[FisixOS] amd: brand = ");
            debug_print(acpu.brand);
            debug_print(", family = ");
            debug_print_u32(acpu.family);
            debug_print(", model = ");
            debug_print_u32(acpu.model);
            debug_print(", generation = ");
            debug_print(amd_generation_name(acpu.family, acpu.model));
            debug_print("\n");
            if (g_zchip != AMD_Z_NONE) {
                debug_print("[FisixOS] amd: Z-SERIES HANDHELD ");
                debug_print(prof->name);
                debug_print(", ");
                debug_print(prof->zen);
                debug_print(", cores = ");
                debug_print_u32(prof->cores);
                debug_print(", ");
                debug_print(prof->rdna);
                debug_print(" ");
                debug_print_u32(prof->gpu_cus);
                debug_print(" CU, TDP class ");
                debug_print_u32(prof->tdp_min_w);
                debug_print("-");
                debug_print_u32(prof->tdp_max_w);
                debug_print("W (label only, TDP not programmed)\n");
                debug_print("[FisixOS] amd: handheld profile: GOP native 1920x1080/1920x1200 preferred, touch + USB gamepad primary, no PS/2 dependency, NVMe storage, ACPI poweroff path checked\n");
                if (boot_info->framebuffer_base) {
                    debug_print("[FisixOS] amd: GOP mode ");
                    debug_print_u32(boot_info->framebuffer_width);
                    debug_print("x");
                    debug_print_u32(boot_info->framebuffer_height);
                    debug_print(" handheld score = ");
                    debug_print_u32((uint32_t)amd_zseries_gop_mode_score(
                        boot_info->framebuffer_width,
                        boot_info->framebuffer_height));
                    debug_print(" (firmware-selected mode kept)\n");
                }
                debug_print("[FisixOS] amd: GAMING MODE auto-enter at GUI start\n");
            } else {
                debug_print("[FisixOS] amd: not a Z-series handheld chip\n");
            }
        } else {
            debug_print("[FisixOS] amd: no AuthenticAMD CPU\n");
        }
        if (amd_gpu_detect(&agpu)) {
            debug_print("[FisixOS] amd: GPU device ");
            debug_print_hex16(agpu.device_id);
            debug_print(" = ");
            debug_print(agpu.igpu_name);
            if (agpu.rdna[0]) {
                debug_print(" (");
                debug_print(agpu.rdna);
                debug_print(")");
            }
            debug_print(", zseries_class = ");
            debug_print_u32((uint32_t)agpu.zseries_class);
            debug_print(", display = GOP framebuffer, accelerated = 0\n");
        } else {
            debug_print("[FisixOS] amd: no AMD display device found\n");
        }
        debug_print("[FisixOS] amd: ACPI available = ");
        debug_print_u32((uint32_t)acpi_is_available());
        debug_print(" (battery via ACPI not claimed; S5 poweroff path in acpi.c)\n");
    }
    {
        pci_device_t gpu;
        if (pci_find_device_class(PCI_CLASS_DISPLAY, &gpu)) {
            debug_print("[FisixOS] driver: PCI display found, bus = ");
            debug_print_u32(gpu.bus);
            debug_print(", device = ");
            debug_print_u32(gpu.device);
            debug_print(", vendor = ");
            debug_print_hex16(gpu.vendor_id);
            debug_print(", device_id = ");
            debug_print_hex16(gpu.device_id);
            debug_print(", BAR0 = ");
            debug_print_hex32(pci_read_bar(&gpu, 0));
            debug_print(" (full Iris Xe driver NOT implemented)\n");
        } else {
            debug_print("[FisixOS] driver: no PCI display controller found\n");
        }
    }
    if (boot_info->framebuffer_base) {
        debug_print("[FisixOS] driver: GOP framebuffer base = ");
        debug_print_u64(boot_info->framebuffer_base);
        debug_print(", size = ");
        debug_print_u32(boot_info->framebuffer_width);
        debug_print("x");
        debug_print_u32(boot_info->framebuffer_height);
        debug_print(", pitch = ");
        debug_print_u32(boot_info->framebuffer_pitch);
        debug_print(" (firmware framebuffer, not Iris Xe acceleration)\n");
    } else {
        debug_print("[FisixOS] driver: no GOP framebuffer found by loader\n");
    }
    smbios_set_table(boot_info->smbios);
    if (smbios_is_available()) {
        debug_print("[FisixOS] driver: BIOS vendor = ");
        debug_print(smbios_bios_vendor());
        debug_print(", version = ");
        debug_print(smbios_bios_version());
        debug_print(", date = ");
        debug_print(smbios_bios_date());
        debug_print("\n");
    } else {
        debug_print("[FisixOS] driver: no SMBIOS table found by loader\n");
    }
    fb_stage("DRIVERS APIC PCI");
    touchscreen_init();
    debug_print("[FisixOS] driver: touchscreen = USB HID digitizer via xHCI when present, plus laptop HID-over-I2C digitizers probed below\n");

    /* Latitude 5420 boot drivers. */
    debug_print("[FisixOS] boot: acpi_available = ");
    debug_print_u32((uint32_t)acpi_is_available());
    debug_print(", rsdp = ");
    debug_print_u64((uint64_t)(uintptr_t)boot_info->rsdp);
    debug_print("\n");
    {
        apic_info_t apic;
        if (apic_detect(&apic)) {
            debug_print("[FisixOS] boot: Local APIC base = ");
            debug_print_u64(apic.base);
            debug_print(", enabled = ");
            debug_print_u32((uint32_t)apic.enabled);
            debug_print(", version = ");
            debug_print_hex32(apic.version);
            debug_print("\n");
        } else {
            debug_print("[FisixOS] boot: Local APIC not found\n");
        }
    }
    {
        pci_device_t list[64]; int count = 0, i;
        pci_scan_all(list, 64, &count);
        debug_print("[FisixOS] boot: PCI devices found = ");
        debug_print_u32((uint32_t)count);
        debug_print("\n");
        for (i = 0; i < count && i < 64; i++) {
            debug_print("[FisixOS] boot: PCI ");
            debug_print_u32(list[i].bus);
            debug_print(":");
            debug_print_u32(list[i].device);
            debug_print(".");
            debug_print_u32(list[i].function);
            debug_print(" class ");
            debug_print_hex16((uint16_t)list[i].class_code);
            debug_print(" vendor ");
            debug_print_hex16(list[i].vendor_id);
            debug_print(" device ");
            debug_print_hex16(list[i].device_id);
            debug_print("\n");
        }
    }
    fb_stage("PS2 KEYBOARD");
    if (g_zchip != AMD_Z_NONE) {
        /* Handhelds have no PS/2 keyboard; do not probe a
           controller that is not there. Touch + USB gamepad
           are the primary input on this profile. */
        debug_print("[FisixOS] boot: PS/2 probe skipped (Z-series handheld, touch/gamepad primary)\n");
    } else if (ps2kbd_init()) debug_print("[FisixOS] boot: PS/2 keyboard controller OK\n");
    else debug_print("[FisixOS] boot: PS/2 keyboard controller NOT present / test failed (timeout, not a hang)\n");
    {
        nvme_info_t nv;
        fb_stage("NVME");
        if (nvme_init(&nv)) {
            uint8_t lba0[512];
            debug_print("[FisixOS] boot: NVMe WORKING, model = ");
            debug_print(nv.model);
            debug_print(", serial = ");
            debug_print(nv.serial);
            debug_print(", ns_size_lba = ");
            debug_print_u64(nv.ns_size_lba);
            debug_print(", lba_bytes = ");
            debug_print_u32(nv.lba_data_size);
            debug_print("\n");
            if (nvme_read_lba(0, lba0)) {
                int i;
                debug_print("[FisixOS] boot: NVMe READ LBA0 OK, first 16 bytes = ");
                for (i = 0; i < 16; i++) {
                    const char *digits = "0123456789ABCDEF";
                    char b[3]; b[0]=digits[(lba0[i]>>4)&0xF]; b[1]=digits[lba0[i]&0xF]; b[2]='\0';
                    debug_print(b);
                }
                debug_print("\n");
            } else {
                debug_print("[FisixOS] boot: NVMe READ LBA0 FAILED\n");
            }
            /* NTFS scan (read-only): find an NTFS partition on this
               disk and keep its root listing for the GUI NTFS screen. */
            ntfs_kernel_scan();
            if (ntfs_kernel_found()) debug_print("[FisixOS] boot: NTFS volume found on NVMe\n");
            else debug_print("[FisixOS] boot: no NTFS volume on NVMe\n");
        } else {
            debug_print("[FisixOS] boot: NVMe init failed / no NVMe controller found\n");
        }
    }
    {
        xhci_info_t xh;
        fb_stage("XHCI");
        if (xhci_init(&xh)) {
            debug_print("[FisixOS] boot: xHCI RUNNING, version ");
            debug_print_hex16(xh.version);
            debug_print(", ports ");
            debug_print_u32(xh.ports);
            debug_print(", connected ");
            debug_print_u32(xh.connected);
            debug_print(" (device enumeration / HID input NOT implemented yet)\n");
            {
                uint8_t slot = 0; uint32_t psc0 = 0;
                if (xhci_enumerate_first(&slot, &psc0)) {
                    debug_print("[FisixOS] boot: xHCI ENUMERATED first device, slot = ");
                    debug_print_u32(slot);
                    debug_print(", portsc = ");
                    debug_print_hex32(psc0);
                    debug_print("\n");
                    {
                        xhci_hid_t hid;
                        if (xhci_hid_init(&hid)) {
                            debug_print("[FisixOS] boot: xHCI HID OK, vendor ");
                            debug_print_hex16(hid.vendor_id);
                            debug_print(", product ");
                            debug_print_hex16(hid.product_id);
                            debug_print(", kind ");
                            debug_print_u32((uint32_t)hid.kind);
                            debug_print(", ep ");
                            debug_print_hex16(hid.endpoint_address);
                            debug_print(", mps ");
                            debug_print_u32(hid.max_packet);
                            debug_print("\n");
                            if (hid.kind == XHCI_HID_TRACKBALL) debug_print("[FisixOS] boot: xHCI HID TRACKBALL (Logitech trackball, direct support)\n");
                            if (hid.kind == XHCI_HID_GAMEPAD) debug_print("[FisixOS] boot: xHCI HID GAMEPAD (handheld controller, D-pad/stick/A/B wired to Gaming mode)\n");
                            g_hid_ready = 1;
                            /* Mouse scan: if the first HID is not a mouse
                             * (keyboard/tablet, or the boot drive took
                             * port 1), a USB mouse on another port was
                             * previously never tried. Scan for it now. */
                            if (hid.kind == XHCI_HID_GAMEPAD) {
                                /* Keep the gamepad: on a handheld
                                   it is the primary input, a mouse
                                   scan must not replace it. */
                                debug_print("[FisixOS] boot: keeping USB gamepad as primary HID\n");
                            } else if (g_zchip != AMD_Z_NONE &&
                                       hid.kind != XHCI_HID_TOUCH) {
                                /* Handheld: built-in controller may
                                   enumerate after the touch panel.
                                   Look for the gamepad first. */
                                xhci_hid_t phid;
                                if (xhci_hid_scan_gamepad(&phid)) {
                                    debug_print("[FisixOS] boot: xHCI gamepad scan found controller, vendor ");
                                    debug_print_hex16(phid.vendor_id);
                                    debug_print(", product ");
                                    debug_print_hex16(phid.product_id);
                                    debug_print("\n");
                                    g_hid_ready = 1;
                                } else {
                                    debug_print("[FisixOS] boot: xHCI gamepad scan: no USB gamepad on other ports, keeping first HID (touch still works)\n");
                                }
                            } else if (hid.kind != XHCI_HID_MOUSE && hid.kind != XHCI_HID_TRACKBALL) {
                                xhci_hid_t mhid;
                                if (xhci_hid_scan_mouse(&mhid)) {
                                    debug_print("[FisixOS] boot: xHCI mouse scan found mouse, vendor ");
                                    debug_print_hex16(mhid.vendor_id);
                                    debug_print(", product ");
                                    debug_print_hex16(mhid.product_id);
                                    debug_print(", kind ");
                                    debug_print_u32((uint32_t)mhid.kind);
                                    debug_print("\n");
                                    g_hid_ready = 1;
                                } else {
                                    debug_print("[FisixOS] boot: xHCI mouse scan: no USB mouse on other ports, keeping first HID\n");
                                }
                            }
                        } else {
                            debug_print("[FisixOS] boot: xHCI HID init failed (not a HID device, or endpoint config failed), trying mouse scan on other ports\n");
                            {
                                xhci_hid_t mhid;
                                if (xhci_hid_scan_mouse(&mhid)) {
                                    debug_print("[FisixOS] boot: xHCI mouse scan found mouse, vendor ");
                                    debug_print_hex16(mhid.vendor_id);
                                    debug_print(", product ");
                                    debug_print_hex16(mhid.product_id);
                                    debug_print(", kind ");
                                    debug_print_u32((uint32_t)mhid.kind);
                                    debug_print("\n");
                                    g_hid_ready = 1;
                                } else {
                                    debug_print("[FisixOS] boot: xHCI mouse scan: no USB mouse found\n");
                                }
                            }
                        }
                    }
                } else {
                    debug_print("[FisixOS] boot: xHCI enumeration failed (slot/address stage)\n");
                }
            }
        } else {
            debug_print("[FisixOS] boot: xHCI init failed / no xHCI controller found\n");
        }
    }
    {
        fb_stage("WWAN GENERIC AUDIO NET");
        wwan_init();
    }
    {
        generic_init_all();
        /* Audio, 2026-10-29: PC speaker beep, not HDA. See drivers/audio.h. */
        audio_init();
        debug_print("[FisixOS] audio: PC speaker ready\n");
        audio_beep(660, 120);
        audio_beep(880, 120);
#ifndef FISIX_NO_INTERNET_DRIVER
        e1000_init_kernel();
        net_init();
#endif
    }
    {
        latitude5420_boot_t chk;
        fb_stage("LATITUDE CHECK");
        latitude5420_check(&chk);
        chk.gop = boot_info->framebuffer_base != 0;
        debug_print("[FisixOS] boot: Latitude 5420 checklist: tiger_lake=");
        debug_print_u32((uint32_t)chk.cpu_tiger_lake);
        debug_print(" acpi="); debug_print_u32((uint32_t)chk.acpi);
        debug_print(" pci="); debug_print_u32((uint32_t)chk.pci_count);
        debug_print(" apic="); debug_print_u32((uint32_t)chk.apic);
        debug_print(" gop="); debug_print_u32((uint32_t)chk.gop);
        debug_print(" ps2="); debug_print_u32((uint32_t)chk.ps2kbd);
        debug_print(" nvme="); debug_print_u32((uint32_t)chk.nvme);
        debug_print(" xhci="); debug_print_u32((uint32_t)chk.xhci);
        debug_print(" serial_io="); debug_print_u32((uint32_t)chk.serial_io);
        debug_print(" ethernet="); debug_print_u32((uint32_t)chk.ethernet);
        debug_print(" wifi_cnvi=0 (not claimed) smbios="); debug_print_u32((uint32_t)chk.smbios);
        debug_print("\n");
    }

    {
        /* Generic I2C HID, multi-device since 2026-12-14:
         * built-in laptop touchpads AND touchscreens stay live
         * at the same time (Latitude 5410/5420/5430/5440, HP
         * Spectre x360), not USB, not PS/2. Bounded probe: if
         * no I2C HID device is found, this just logs and the
         * kernel continues with PS/2 / USB / keyboard. Every
         * device found gets its own boot-log line so a
         * bare-metal log identifies each panel. */
        int di, ndev;
        fb_stage("I2C HID PROBE");
        if (i2c_hid_init(0)) {
            ndev = i2c_hid_device_count();
            for (di = 0; di < ndev; di++) {
                i2c_hid_info_t ii;
                if (!i2c_hid_device_info(di, &ii)) continue;
                debug_print("[FisixOS] boot: I2C HID dev ");
                debug_print_u32((uint32_t)di);
                debug_print(" OK, vendor ");
                debug_print_hex16(ii.vendor_id);
                debug_print(", product ");
                debug_print_hex16(ii.product_id);
                debug_print(", slave ");
                debug_print_u32(ii.slave_addr);
                debug_print(", kind ");
                debug_print_u32((uint32_t)ii.kind);
                debug_print(ii.kind == I2C_HID_KIND_TOUCHSCREEN
                                ? " (touchscreen)"
                            : ii.kind == I2C_HID_KIND_TOUCHPAD
                                ? " (touchpad)"
                            : ii.kind == I2C_HID_KIND_TABLET
                                ? " (tablet/pen)"
                                : " (relative)");
                debug_print(", max ");
                debug_print_u32(ii.logical_max_x);
                debug_print("x");
                debug_print_u32(ii.logical_max_y);
                debug_print(", contacts ");
                debug_print_u32((uint32_t)ii.num_contacts);
                debug_print(", power ");
                debug_print_u32((uint32_t)ii.power_ok);
                debug_print(", reset ");
                debug_print_u32((uint32_t)ii.reset_ok);
                debug_print("\n");
            }
            g_i2c_ready = 1;
        } else {
            debug_print("[FisixOS] boot: I2C HID not found (no Serial IO I2C HID device, or probe failed - keyboard/USB still work)\n");
        }
    }

    fb_stage("EARLY SETUP DONE");
    debug_print("[FisixOS] Kernel early setup complete.\n");
    if (boot_info->framebuffer_base) {
        fb_stage("GUI INIT");
        gui_init(boot_info->framebuffer_base, boot_info->framebuffer_width, boot_info->framebuffer_height, boot_info->framebuffer_pitch);
        if (gui_is_ready()) {
            fb_stage("GUI DRAW");
            gui_show_boot_logo();
#ifdef FISIX_MOBILE
            debug_print("[FisixOS] Rebound OS mobile build -- touch-first, phone/tablet\n");
#endif
            /* LVGL GNOME-style shell IS the UI now, baked in
             * (2026-11-19, restyled from Win8 tiles 2026-11-30):
             * no old-desktop fallback any more.
             * gui.c still owns input, the cursor, and the app
             * windows opened from an icon. */
#ifdef FISIX_TERMINAL_ONLY
            debug_print("[FisixOS] Terminal-only build: LVGL shell skipped, batch/serial terminal only\n");
#else
            lvgl_port_init(boot_info->framebuffer_base, boot_info->framebuffer_width,
                           boot_info->framebuffer_height, boot_info->framebuffer_pitch);
#ifdef FISIX_MOBILE
            /* Rebound OS (mobile): the launcher shell — home screen,
             * Glance feed and app drawer — instead of the GNOME
             * desktop shell. Same LVGL stack, same app-open path. */
            lvgl_rebound_init();
            lvgl_rebound_show();
            debug_print("[FisixOS] GUI_START LVGL Rebound launcher drawn\n");
#else
            lvgl_win8_init();
            lvgl_win8_show();
            debug_print("[FisixOS] GUI_START LVGL GNOME-style shell drawn\n");
#ifdef FISIX_LBAE
            /* LBAE (docs/LBAE.md): KDE Plasma is the default
               desktop session definition; entering the desktop
               attempts it first and falls back to this LVGL
               desktop with the blocker logged. On Z-series
               handhelds Gaming mode is still the entry point
               and the LBAE desktop session is entered when
               Gaming mode exits (lvgl_gaming.c). */
            lbae_set_logger(debug_print);
            lbae_init();
#endif
            if (gaming_should_auto_enter(g_zchip)) {
                lvgl_gaming_show(g_zchip);
                debug_print("[FisixOS] GUI_START GAMING MODE (Z-series auto-enter)\n");
#ifdef FISIX_LBAE
            } else {
                lbae_enter_desktop_session("boot");
#endif
            }
#endif
            while (1) {
                gui_poll_input();
#ifndef FISIX_NO_INTERNET_DRIVER
                net_poll();
#endif
                if (g_hid_ready) {
                    xhci_hid_report_t rep;
                    int r = xhci_hid_poll(&rep);
                    if (r > 0) {
                        if (rep.kind == XHCI_HID_GAMEPAD) {
                            lvgl_gaming_gamepad(rep.gamepad_buttons,
                                                rep.hat,
                                                rep.stick_x,
                                                rep.stick_y);
                        } else if (rep.kind == XHCI_HID_TRACKBALL) {
                            gui_trackball_move(rep.dx, rep.dy, rep.buttons);
                        } else if (rep.kind == XHCI_HID_MOUSE) {
                            gui_usb_move(rep.dx, rep.dy, rep.buttons);
                        } else if (rep.kind == XHCI_HID_TABLET || rep.kind == XHCI_HID_TOUCH) {
                            /* rep.len < 5 means no X/Y (see xhci poll).
                               Also ignore a single (0,0) absolute report:
                               VirtualBox tablets can send one on hover/
                               window-enter, and applying it snaps the
                               cursor to the top-left corner. A real move
                               to the top-left sends (0,0) repeatedly,
                               so the second consecutive one is applied. */
                            static int tablet_zero_seen = 0;
                            if (rep.len >= 5) {
                                uint32_t mx = rep.logical_max_x ? rep.logical_max_x : 32767;
                                uint32_t my = rep.logical_max_y ? rep.logical_max_y : 32767;
                                int sx = touchscreen_scale_axis(rep.abs_x, 0, (int32_t)mx, gui_width());
                                int sy = touchscreen_scale_axis(rep.abs_y, 0, (int32_t)my, gui_height());
                                if (sx == 0 && sy == 0 && !rep.down && !tablet_zero_seen) { tablet_zero_seen = 1; }
                                else {
                                    tablet_zero_seen = 0;
                                    touchscreen_update_absolute(sx, sy, rep.down);
                                    gui_touch_set(sx, sy, rep.down);
                                }
                            }
                        }
                    }
                }
                if (g_i2c_ready) {
                    /* Poll every I2C HID device: touchpad and
                       touchscreen are both live, neither starves
                       the other. Absolute reports go through the
                       touch layer, which owns primary-contact
                       selection, framebuffer scaling and clean
                       down/up edges into gui_touch_set. */
                    int di, ndev = i2c_hid_device_count();
                    for (di = 0; di < ndev; di++) {
                        i2c_hid_report_t irep;
                        if (i2c_hid_poll_device(di, &irep) <= 0)
                            continue;
                        if (irep.kind == I2C_HID_KIND_RELATIVE) {
                            gui_usb_move(irep.dx, irep.dy, irep.buttons);
                        } else {
                            touchscreen_dispatch_i2c(di, &irep,
                                                     gui_width(),
                                                     gui_height());
                        }
                    }
                }
                gui_tick();
                lvgl_port_tick();
                __asm__ volatile ("pause");
            }
#endif /* FISIX_TERMINAL_ONLY */
        }
    }
    debug_print("[FisixOS] Entering idle loop (no framebuffer for GUI).\n");

halt:
    while (1) {
        __asm__ volatile ("hlt");
    }
}
