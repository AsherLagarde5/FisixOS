/* FisixOS bootloader microkernel server tasks. See mk_servers.h.
 *
 * Post-ExitBootServices code: no UEFI boot-services calls, no
 * malloc, no libc. Servers communicate only through microkernel
 * IPC capability handles; the supervisor loop at the bottom
 * reports and restarts a crashed server without stopping the
 * core. External OS selection goes through BOOTNEXT.JSON +
 * warm reset (storage server writes and verifies the file,
 * then the menu task asks runtime services to reset).
 */
#include "mk_servers.h"
#include "bootnext.h"
#include "mk_font.h"
#include "fat.h"
#include "block.h"
#include "nvme.h"
#include "part.h"

/* ---- tiny helpers (no libc) ---- */
static size_t mk_len(const char *s) { size_t n = 0; while (s && s[n]) n++; return n; }
static void mk_copy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!dst || cap == 0) return;
    while (src && src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}
static void mk_cat(char *dst, size_t cap, const char *src)
{
    size_t n = mk_len(dst), i = 0;
    while (src && src[i] && n + 1 < cap) dst[n++] = src[i++];
    if (cap) dst[n] = 0;
}
static void mk_cat_num(char *dst, size_t cap, uint64_t v)
{
    char tmp[24]; int i = 0;
    if (v == 0) { mk_cat(dst, cap, "0"); return; }
    while (v && i < 23) { tmp[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i > 0) { char c[2]; c[0] = tmp[--i]; c[1] = 0; mk_cat(dst, cap, c); }
}
static int mk_eq(const char *a, const char *b)
{
    size_t i = 0;
    while (a[i] && b[i]) { if (a[i] != b[i]) return 0; i++; }
    return a[i] == b[i];
}
static void mk_memset(void *p, int v, size_t n)
{
    uint8_t *b = (uint8_t *)p; size_t i;
    for (i = 0; i < n; i++) b[i] = (uint8_t)v;
}
static void mk_memcpy(void *d, const void *s, size_t n)
{
    uint8_t *dd = (uint8_t *)d; const uint8_t *ss = (const uint8_t *)s; size_t i;
    for (i = 0; i < n; i++) dd[i] = ss[i];
}

/* ---- serial (COM1) ---- */
static void ser_outb(uint16_t port, uint8_t v)
{ __asm__ volatile ("outb %0, %1" : : "a"(v), "Nd"(port)); }
static uint8_t ser_inb(uint16_t port)
{ uint8_t v; __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static void ser_init(void)
{
    ser_outb(0x3F8 + 1, 0x00); ser_outb(0x3F8 + 3, 0x80);
    ser_outb(0x3F8 + 0, 0x01); ser_outb(0x3F8 + 1, 0x00);
    ser_outb(0x3F8 + 3, 0x03); ser_outb(0x3F8 + 2, 0xC7);
    ser_outb(0x3F8 + 4, 0x0B);
}
static void ser_putc(char c)
{
    uint32_t t = 100000;
    while ((ser_inb(0x3F8 + 5) & 0x20) == 0 && t-- > 0) { }
    ser_outb(0x3F8, (uint8_t)c);
}
static void ser_puts(const char *s)
{
    size_t i;
    for (i = 0; s && s[i]; i++) { if (s[i] == '\n') ser_putc('\r'); ser_putc(s[i]); }
}
static int ser_getc(void)
{
    if ((ser_inb(0x3F8 + 5) & 0x01) == 0) return -1;
    return ser_inb(0x3F8);
}

/* ---- IPC message ---- */
enum {
    MSG_CONSOLE_LINE = 1,  /* menu -> console: print text line */
    MSG_KEY = 2,           /* input -> menu: arg = character */
    MSG_WRITE_BOOTNEXT = 3,/* menu -> storage: shared JSON ready */
    MSG_STORAGE_RESULT = 4 /* storage -> menu: arg 0 ok, <0 error */
};
typedef struct {
    uint32_t type;
    int32_t arg;
    char text[240];
} mk_msg_t;

static mk_kernel_t mk_kern;
static const mk_handoff_t *mk_ho;
static mk_task_id_t t_console, t_input, t_storage, t_menu;
static mk_cap_t cap_console_send, cap_console_recv;
static mk_cap_t cap_input_send, cap_storage_result_send, cap_menu_recv;
static mk_cap_t cap_storage_send, cap_storage_recv;
static char shared_bootnext_json[BN_MAX_JSON];
static size_t shared_bootnext_len;
static volatile int mk_want_reset; /* 1 warm, 2 shutdown */

/* ---- console server: GOP framebuffer text + serial mirror ---- */
#define CON_COLS 160
#define CON_ROWS 64
static char con_lines[CON_ROWS][CON_COLS];
static int con_row_count;
static void con_draw(void)
{
    uint32_t *fb;
    uint32_t w, h, pitch, cols, rows, r, c;
    int start;
    if (!mk_ho->fb_base) return;
    fb = (uint32_t *)(uintptr_t)mk_ho->fb_base;
    w = mk_ho->fb_width; h = mk_ho->fb_height; pitch = mk_ho->fb_pitch;
    if (!w || !h || pitch < w) return;
    cols = w / 8; if (cols > CON_COLS) cols = CON_COLS;
    rows = h / 16; if (rows > CON_ROWS) rows = CON_ROWS;
    { uint32_t x, y; for (y = 0; y < h; y++) for (x = 0; x < w; x++) fb[(uint64_t)y * pitch + x] = 0x00101820u; }
    start = con_row_count - (int)rows;
    if (start < 0) start = 0;
    for (r = 0; r < rows && start + (int)r < con_row_count; r++) {
        const char *line = con_lines[start + (int)r];
        for (c = 0; c < cols && line[c]; c++) {
            unsigned char ch = (unsigned char)line[c];
            const uint8_t *g;
            int gy, gx;
            if (ch < ' ' || ch > '~') ch = '?';
            g = mk_font[ch - ' '];
            for (gy = 0; gy < 8; gy++)
                for (gx = 0; gx < 8; gx++)
                    if (g[gy] & (0x80 >> gx)) {
                        uint32_t px = c * 8 + (uint32_t)gx;
                        uint32_t py = r * 16 + (uint32_t)gy * 2;
                        fb[(uint64_t)py * pitch + px] = 0x00E8F0E8u;
                        fb[(uint64_t)(py + 1) * pitch + px] = 0x00E8F0E8u;
                    }
        }
    }
}
static void console_step(void *arg)
{
    mk_msg_t msg; size_t out_len = 0; mk_task_id_t sender = -1;
    (void)arg;
    if (mk_recv(&mk_kern, t_console, cap_console_recv, &msg, sizeof(msg),
                &out_len, &sender) != MK_OK) return;
    if (msg.type != MSG_CONSOLE_LINE) return;
    msg.text[sizeof(msg.text) - 1] = 0;
    ser_puts(msg.text);
    ser_puts("\n");
    if (con_row_count >= CON_ROWS) {
        int i;
        for (i = 1; i < CON_ROWS; i++) mk_memcpy(con_lines[i - 1], con_lines[i], CON_COLS);
        con_row_count = CON_ROWS - 1;
    }
    mk_copy(con_lines[con_row_count++], CON_COLS, msg.text);
    con_draw();
}
static void con_print(const char *line)
{
    mk_msg_t msg;
    mk_memset(&msg, 0, sizeof(msg));
    msg.type = MSG_CONSOLE_LINE;
    mk_copy(msg.text, sizeof(msg.text), line);
    (void)mk_send(&mk_kern, t_menu, cap_console_send, &msg, sizeof(msg));
}

/* ---- input server: PS/2 set-1 + serial ---- */
static const char ps2_map[128] = {
    0,27,'1','2','3','4','5','6','7','8','9','0','-','=',8,9,
    'q','w','e','r','t','y','u','i','o','p','[',']','\n',0,'a','s',
    'd','f','g','h','j','k','l',';','\'','`',0,'\\','z','x','c','v',
    'b','n','m',',','.','/',0,'*',0,' ',0,0,0,0,0,0,
    0,0,0,0,0,0,0,'7','8','9','-','4','5','6','+', '1',
    '2','3','0','.',0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};
static void input_step(void *arg)
{
    int c = -1, tries;
    (void)arg;
    for (tries = 0; tries < 16 && c < 0; tries++) {
        if (ser_inb(0x64) & 0x01) {
            uint8_t sc = ser_inb(0x60);
            if (sc < 128 && ps2_map[sc]) c = ps2_map[sc];
        }
    }
    if (c < 0) c = ser_getc();
    if (c < 0) return;
    if (c == '\r') c = '\n';
    { mk_msg_t msg; mk_memset(&msg, 0, sizeof(msg));
      msg.type = MSG_KEY; msg.arg = c;
      (void)mk_send(&mk_kern, t_input, cap_input_send, &msg, sizeof(msg)); }
}

/* ---- storage server: NVMe + FAT32 BOOTNEXT.JSON write ---- */
static int storage_write_bootnext(void)
{
    nvme_info_t nv;
    fisix_block_dev_t dev;
    part_table_t table;
    int i;
    if (!mk_ho->scratch || mk_ho->scratch_size < 1024 * 1024) return -10;
    if (!nvme_init(&nv)) return -11; /* no NVMe: honest failure */
    if (nvme_block_dev(&dev) != 0) return -12;
    if (part_probe(&dev, &table) != 0) return -13;
    for (i = 0; i < table.count; i++) {
        part_entry_t *e = &table.entries[i];
        uint64_t bytes;
        int is32 = 0, prefer;
        static const uint8_t esp_guid[16] = {
            0x28,0x73,0x2A,0xC1,0x1F,0xF8,0xD2,0x11,
            0xBA,0x4B,0x00,0xA0,0xC9,0x3E,0xC9,0x3B };
        int g, is_esp = 1;
        for (g = 0; g < 16; g++) if (e->type_guid[g] != esp_guid[g]) is_esp = 0;
        if (!is_esp) continue;
        bytes = (e->last_lba - e->first_lba + 1) * 512ULL;
        if (bytes * 2 > mk_ho->scratch_size) continue; /* need orig+modified */
        if (block_read_bytes(&dev, e->first_lba * 512ULL,
                             mk_ho->scratch, (size_t)bytes) != 0) continue;
        { uint64_t k; for (k = 0; k < bytes; k++)
              mk_ho->scratch[bytes + k] = mk_ho->scratch[k]; }
        if (!fat_probe(mk_ho->scratch, (size_t)bytes, &is32) || !is32) continue;
        prefer = fat_exists(mk_ho->scratch, (size_t)bytes, "FISIXOS");
        (void)prefer; /* first writable ESP wins in v1; FISIXOS dir created below */
        if (fat_mkdir(mk_ho->scratch, (size_t)bytes, "FISIXOS") != FAT_OK &&
            !fat_exists(mk_ho->scratch, (size_t)bytes, "FISIXOS")) continue;
        if (fat_write_file(mk_ho->scratch, (size_t)bytes,
                           "FISIXOS/BOOTNEXT.JSON",
                           (const uint8_t *)shared_bootnext_json,
                           (uint32_t)shared_bootnext_len) != FAT_OK) continue;
        /* Write only changed sectors: whole-ESP rewrite is
         * slow and stresses the unproven NVMe write path. */
        { uint64_t sec;
          for (sec = 0; sec < bytes / 512; sec++) {
              uint64_t k; int diff = 0;
              for (k = 0; k < 512; k++)
                  if (mk_ho->scratch[sec * 512 + k] !=
                      mk_ho->scratch[bytes + sec * 512 + k]) { diff = 1; break; }
              if (!diff) continue;
              if (dev.write(dev.ctx, e->first_lba + sec, 1,
                            mk_ho->scratch + sec * 512) != 0) return -14;
          } }
        if (block_flush(&dev) != 0) return -15;
        /* Read back changed sectors and verify byte-identical
         * (whole-ESP re-read via single-sector NVMe reads is
         * needlessly slow; unchanged sectors were not written). */
        { uint64_t sec;
          static uint8_t verify_sector[512];
          for (sec = 0; sec < bytes / 512; sec++) {
              uint64_t k; int diff = 0;
              for (k = 0; k < 512; k++)
                  if (mk_ho->scratch[sec * 512 + k] !=
                      mk_ho->scratch[bytes + sec * 512 + k]) { diff = 1; break; }
              if (!diff) continue;
              if (dev.read(dev.ctx, e->first_lba + sec, 1,
                           verify_sector) != 0) return -16;
              for (k = 0; k < 512; k++)
                  if (verify_sector[k] != mk_ho->scratch[sec * 512 + k])
                      return -19;
          } }
        return 0;
    }
    return -20; /* no writable ESP found */
}
static void storage_step(void *arg)
{
    mk_msg_t msg; size_t out_len = 0; mk_task_id_t sender = -1;
    (void)arg;
    if (mk_recv(&mk_kern, t_storage, cap_storage_recv, &msg, sizeof(msg),
                &out_len, &sender) != MK_OK) return;
    if (msg.type != MSG_WRITE_BOOTNEXT) return;
    { int rc = storage_write_bootnext();
      mk_msg_t reply; mk_memset(&reply, 0, sizeof(reply));
      reply.type = MSG_STORAGE_RESULT; reply.arg = rc;
      (void)mk_send(&mk_kern, t_storage, cap_storage_result_send, &reply, sizeof(reply)); }
}

/* ---- menu / terminal task ---- */
static char menu_line[128];
static int menu_line_len;
static int menu_waiting_storage;
static int menu_pending_entry;
static void menu_print_entries(void)
{
    int i;
    con_print("Boot entries (external OSes reboot via BOOTNEXT.JSON):");
    for (i = 0; i < mk_ho->entry_count; i++) {
        const bd_entry_t *e = &mk_ho->entries[i];
        char buf[240];
        buf[0] = 0;
        mk_cat(buf, sizeof(buf), "  ");
        mk_cat_num(buf, sizeof(buf), (uint64_t)(i + 1));
        mk_cat(buf, sizeof(buf), ") ");
        mk_cat(buf, sizeof(buf), e->label);
        mk_cat(buf, sizeof(buf), "  [");
        mk_cat(buf, sizeof(buf), e->vendor[0] ? e->vendor : "-");
        mk_cat(buf, sizeof(buf), "] ");
        mk_cat(buf, sizeof(buf), e->path);
        if (e->kind == BD_KIND_LINUX_DIRECT) mk_cat(buf, sizeof(buf), " (direct)");
        if (e->kind == BD_KIND_LINUX_GRUB_FALLBACK) mk_cat(buf, sizeof(buf), " (via GRUB/shim)");
        con_print(buf);
    }
    if (mk_ho->entry_count == 0) con_print("  (none detected)");
}
static void menu_boot_entry(int idx)
{
    const bd_entry_t *e;
    bootnext_t bn;
    size_t len = 0;
    int i;
    if (idx < 0 || idx >= mk_ho->entry_count) { con_print("No such entry."); return; }
    e = &mk_ho->entries[idx];
    if (e->kind == BD_KIND_FISIXOS) {
        con_print("FisixOS boots by direct handoff from the UEFI menu.");
        con_print("Type reboot, then pick FisixOS there (no JSON needed).");
        return;
    }
    mk_memset(&bn, 0, sizeof(bn));
    bn.version = 1;
    bn.action = (e->action == BD_ACTION_LINUX_DIRECT) ? 1 : 0;
    mk_copy(bn.label, sizeof(bn.label), e->label);
    mk_copy(bn.vendor, sizeof(bn.vendor), e->vendor);
    mk_copy(bn.loader, sizeof(bn.loader), e->path);
    mk_copy(bn.cmdline, sizeof(bn.cmdline), e->cmdline);
    bn.initrd_count = e->initrd_count;
    if (bn.initrd_count > BN_MAX_INITRD) bn.initrd_count = BN_MAX_INITRD;
    for (i = 0; i < bn.initrd_count; i++)
        mk_copy(bn.initrd[i], sizeof(bn.initrd[i]), e->initrd[i]);
    if (bn_serialize(&bn, shared_bootnext_json,
                     sizeof(shared_bootnext_json), &len) != 0) {
        con_print("Could not build BOOTNEXT.JSON for that entry.");
        return;
    }
    shared_bootnext_len = len;
    menu_pending_entry = idx;
    menu_waiting_storage = 1;
    con_print("Writing BOOTNEXT.JSON via storage server...");
    { mk_msg_t msg; mk_memset(&msg, 0, sizeof(msg));
      msg.type = MSG_WRITE_BOOTNEXT;
      if (mk_send(&mk_kern, t_menu, cap_storage_send, &msg, sizeof(msg)) != MK_OK) {
          menu_waiting_storage = 0;
          con_print("Storage server unavailable. Staying in terminal.");
      } }
}
static void menu_command(const char *line)
{
    if (mk_eq(line, "help")) {
        con_print("Commands: help, list, boot <n>, diag, reboot, shutdown");
        con_print("External OS: BOOTNEXT.JSON is written+verified, then warm reset;");
        con_print("Stage A deletes the JSON, then boots it. No reboot loops.");
    } else if (mk_eq(line, "list")) {
        menu_print_entries();
    } else if (line[0] == 'b' && line[1] == 'o' && line[2] == 'o' &&
               line[3] == 't' && line[4] == ' ') {
        int n = 0, i = 5, any = 0;
        while (line[i] >= '0' && line[i] <= '9') { n = n * 10 + (line[i] - '0'); i++; any = 1; }
        if (!any) con_print("usage: boot <n>");
        else menu_boot_entry(n - 1);
    } else if (mk_eq(line, "diag")) {
        char buf[240];
        buf[0] = 0;
        mk_cat(buf, sizeof(buf), "microkernel tasks=4 entries=");
        mk_cat_num(buf, sizeof(buf), (uint64_t)mk_ho->entry_count);
        mk_cat(buf, sizeof(buf), " frames_free=");
        mk_cat_num(buf, sizeof(buf), mk_frames_free(&mk_kern));
        mk_cat(buf, sizeof(buf), " ticks=");
        mk_cat_num(buf, sizeof(buf), mk_ticks(&mk_kern));
        con_print(buf);
        buf[0] = 0;
        mk_cat(buf, sizeof(buf), "fb=");
        mk_cat_num(buf, sizeof(buf), mk_ho->fb_width);
        mk_cat(buf, sizeof(buf), "x");
        mk_cat_num(buf, sizeof(buf), mk_ho->fb_height);
        mk_cat(buf, sizeof(buf), " input=PS/2+serial storage=NVMe+FAT32");
        con_print(buf);
    } else if (mk_eq(line, "reboot")) {
        con_print("Warm reset via runtime services...");
        mk_want_reset = 1;
    } else if (mk_eq(line, "shutdown")) {
        con_print("Shutdown via runtime services...");
        mk_want_reset = 2;
    } else if (line[0]) {
        con_print("Unknown command. Type help.");
    }
    con_print("mk> ");
}
static void menu_step(void *arg)
{
    mk_msg_t msg; size_t out_len = 0; mk_task_id_t sender = -1;
    (void)arg;
    if (mk_recv(&mk_kern, t_menu, cap_menu_recv, &msg, sizeof(msg),
                &out_len, &sender) != MK_OK) return;
    if (msg.type == MSG_STORAGE_RESULT) {
        menu_waiting_storage = 0;
        if (msg.arg == 0) {
            con_print("BOOTNEXT.JSON written and verified. Warm reset now;");
            con_print("Stage A will delete it, then boot the entry.");
            mk_want_reset = 1;
        } else {
            char buf[160]; buf[0] = 0;
            mk_cat(buf, sizeof(buf), "BOOTNEXT write failed (code ");
            mk_cat_num(buf, sizeof(buf), (uint64_t)(-(int64_t)msg.arg));
            mk_cat(buf, sizeof(buf), "). Not rebooting. Staying in terminal.");
            con_print(buf);
            con_print("mk> ");
        }
        return;
    }
    if (msg.type != MSG_KEY) return;
    if (menu_waiting_storage) return;
    { int c = msg.arg;
      if (c == '\n') {
          menu_line[menu_line_len] = 0;
          menu_command(menu_line);
          menu_line_len = 0;
      } else if (c == 8 || c == 127) {
          if (menu_line_len > 0) menu_line_len--;
      } else if (c >= 32 && c < 127 && menu_line_len < 120) {
          char echo[2]; echo[0] = (char)c; echo[1] = 0;
          menu_line[menu_line_len++] = (char)c;
          con_print(echo);
      } }
}

/* ---- supervisor / entry ---- */
static void panic_terminal(const char *why)
{
    ser_puts("\nMICROKERNEL PANIC: ");
    ser_puts(why);
    ser_puts("\nSerial panic terminal. Type r to reboot, s to shutdown.\n");
    for (;;) {
        int c = ser_getc();
        if (c == 'r' && mk_ho->reset_system) mk_ho->reset_system(1, 0, 0, 0);
        if (c == 's' && mk_ho->reset_system) mk_ho->reset_system(2, 0, 0, 0);
        __asm__ volatile ("pause");
    }
}
int mk_bootloader_run(const mk_handoff_t *handoff)
{
    int ep_console, ep_menu, ep_storage;
    uint64_t iter = 0;
    if (!handoff) return -1;
    mk_ho = handoff;
    ser_init();
    /* Enable PS/2 keyboard port (firmware may leave it off
     * after ExitBootServices) and drain stale bytes. */
    { int i; ser_outb(0x64, 0xAE);
      for (i = 0; i < 64 && (ser_inb(0x64) & 0x01); i++) (void)ser_inb(0x60); }
    ser_puts("\nFISIX_MK_START\n");
    mk_init(&mk_kern);
    if (handoff->mem_regions && handoff->mem_region_count > 0)
        (void)mk_frame_init(&mk_kern, handoff->mem_regions,
                            handoff->mem_region_count);
    t_console = mk_task_create(&mk_kern, "console", console_step, 0, 2);
    t_input = mk_task_create(&mk_kern, "input", input_step, 0, 2); /* equal priority: polling input must not starve menu */
    t_storage = mk_task_create(&mk_kern, "storage", storage_step, 0, 2);
    t_menu = mk_task_create(&mk_kern, "menu", menu_step, 0, 2);
    if (t_console < 0 || t_input < 0 || t_storage < 0 || t_menu < 0)
        panic_terminal("task create failed");
    ep_console = mk_endpoint_create(&mk_kern, t_console);
    ep_menu = mk_endpoint_create(&mk_kern, t_menu);
    ep_storage = mk_endpoint_create(&mk_kern, t_storage);
    cap_console_send = mk_cap_grant(&mk_kern, ep_console, t_menu, MK_RIGHT_SEND);
    cap_console_recv = mk_cap_grant(&mk_kern, ep_console, t_console, MK_RIGHT_RECV);
    /* Input and storage both send to the menu endpoint, each
     * with its own capability handle (holder-checked). */
    cap_input_send = mk_cap_grant(&mk_kern, ep_menu, t_input, MK_RIGHT_SEND);
    cap_storage_result_send = mk_cap_grant(&mk_kern, ep_menu, t_storage, MK_RIGHT_SEND);
    cap_menu_recv = mk_cap_grant(&mk_kern, ep_menu, t_menu, MK_RIGHT_RECV);
    cap_storage_send = mk_cap_grant(&mk_kern, ep_storage, t_menu, MK_RIGHT_SEND);
    cap_storage_recv = mk_cap_grant(&mk_kern, ep_storage, t_storage, MK_RIGHT_RECV);
    con_row_count = 0;
    menu_line_len = 0;
    menu_waiting_storage = 0;
    mk_want_reset = 0;
    con_print("FisixOS bootloader microkernel (post-ExitBootServices)");
    con_print("Servers: console, input (PS/2+serial), storage (NVMe+FAT32), menu");
    menu_print_entries();
    con_print("Type help. External OS boot = BOOTNEXT.JSON + warm reset.");
    con_print("mk> ");
    ser_puts("FISIX_MK_TERMINAL_UP\n");
    for (;;) {
        int ran = mk_schedule(&mk_kern);
        iter++;
        if ((iter & 0x3FF) == 0) mk_tick(&mk_kern);
        if (ran < 0) __asm__ volatile ("pause");
        /* Supervisor: restart crashed servers, never die with them. */
        { mk_task_id_t ids[4]; int i;
          ids[0] = t_console; ids[1] = t_input; ids[2] = t_storage; ids[3] = t_menu;
          for (i = 0; i < 4; i++) {
              if (mk_task_state(&mk_kern, ids[i]) == MK_TASK_CRASHED) {
                  ser_puts("FISIX_MK_SERVER_CRASHED restarting\n");
                  (void)mk_task_restart(&mk_kern, ids[i]);
              }
          } }
        if (mk_want_reset) {
            /* Drain console queue briefly so the message shows. */
            int i;
            for (i = 0; i < 64; i++) (void)mk_schedule(&mk_kern);
            if (handoff->reset_system)
                handoff->reset_system(mk_want_reset == 2 ? 2 : 1, 0, 0, 0);
            panic_terminal("reset_system returned");
        }
    }
}
