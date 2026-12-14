#ifndef XHCI_H
#define XHCI_H
#include <stdint.h>
#include "pci.h"
/* xHCI (USB 3) driver, working controller stage: detection + full
   operational bring-up. Latitude 5420 has an Intel xHCI controller
   (PCI class 0x0C, subclass 0x03, prog-if 0x30).
   xhci_init() halts and resets the controller, sets up the Device
   Context Base Address Array, command ring and event ring, sets
   MaxSlots, and starts the controller running (USBCMD RS=1,
   USBSTS HCHalted=0). It then reports port status, including
   connected devices. Device enumeration, slot/endpoint contexts,
   transfer rings and HID input are the next stage, not in v1. */
typedef struct {
    pci_device_t pci;
    uint64_t bar;
    uint16_t version;
    uint8_t ports;
    int running;
    uint8_t connected;
    uint32_t portsc[32];
} xhci_info_t;
int xhci_detect(xhci_info_t *out);
int xhci_init(xhci_info_t *out);
#endif
int xhci_enumerate_first(uint8_t *slot_out, uint32_t *portsc_out);
/* xHCI HID stage 2: full control-transfer enumeration (device/config/
   HID report descriptors), SET_CONFIGURATION, Configure Endpoint for
   the first HID interrupt-IN endpoint, and non-blocking interrupt-IN
   polling. Kinds: 1=relative mouse, 2=keyboard, 3=absolute pointer
   (USB tablet), 4=digitizer/touch screen. */
#define XHCI_HID_MOUSE 1
#define XHCI_HID_KEYBOARD 2
#define XHCI_HID_TABLET 3
#define XHCI_HID_TOUCH 4
#define XHCI_HID_TRACKBALL 5
#define XHCI_HID_GAMEPAD 6
typedef struct {
    uint8_t slot;
    uint16_t vendor_id;
    uint16_t product_id;
    uint8_t interface_number;
    uint8_t interface_protocol;
    uint8_t endpoint_address;
    uint8_t dci;
    uint16_t max_packet;
    uint8_t interval;
    int kind;
    uint32_t logical_max_x;
    uint32_t logical_max_y;
} xhci_hid_t;
typedef struct {
    int kind;
    uint8_t len;
    uint8_t data[64];
    int dx;
    int dy;
    int buttons;
    int wheel;
    int abs_x;
    int abs_y;
    int down;
    /* Gamepad decode (kind == XHCI_HID_GAMEPAD): hat 0..7
       clockwise from up or -1 centred, buttons bit n =
       button n+1, stick percent -100..100. Field offsets
       come from the report descriptor (hid_gamepad.c). */
    int hat;
    uint32_t gamepad_buttons;
    int stick_x;
    int stick_y;
    uint32_t logical_max_x;
    uint32_t logical_max_y;
} xhci_hid_report_t;
int xhci_hid_init(xhci_hid_t *out);
int xhci_hid_poll(xhci_hid_report_t *rep);
int xhci_hid_scan_mouse(xhci_hid_t *out);
/* Same scan, looking for a USB HID gamepad (handheld
   built-in controllers are USB HID gamepads). */
int xhci_hid_scan_gamepad(xhci_hid_t *out);
int xhci_enumerate_port(uint32_t port_in, uint8_t *slot_out, uint32_t *portsc_out);
/* xHCI bulk stage (for usb_storage.c): enumerate the first device,
   parse its config for a Mass Storage interface (class 08, subclass
   06, protocol 50 BOT or 62 UASP), SET_CONFIGURATION, and Configure
   Endpoint for its bulk IN and bulk OUT endpoints. Returns 1 on
   success, filling slot/endpoint/MPS/uasp/vendor/product. UASP is
   reported only; bulk transfers still use BOT TRBs.
   xhci_bulk_transfer() queues one Normal TRB and waits for its
   Transfer Event; returns bytes transferred or -1. Must run after
   xhci_init(). */
int xhci_bulk_init(uint8_t *slot_out, uint8_t *bulk_in_ep, uint8_t *bulk_out_ep,
                   uint16_t *bulk_in_mps, uint16_t *bulk_out_mps,
                   uint8_t *uasp_out, uint16_t *vendor_out, uint16_t *product_out);
int xhci_bulk_transfer(uint8_t slot, uint8_t ep_addr, uint8_t *buf, uint32_t len, int is_in);
