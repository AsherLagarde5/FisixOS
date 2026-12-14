/*
 * Host tests for the FisixOS bootloader microkernel core and the
 * BOOTNEXT.JSON delete-before-boot state machine.
 *
 * Build and run from the repository root:
 *   gcc -std=c99 -Wall -Wextra -Werror \
 *       OSC/tools/microkernel_host_test.c \
 *       OSC/boot/microkernel.c OSC/boot/bootnext.c \
 *       -o /tmp/microkernel_host_test && /tmp/microkernel_host_test
 */
#include <stdio.h>
#include <string.h>

#include "../boot/microkernel.h"
#include "../boot/bootnext.h"

static int checks = 0;
static int failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        checks++;                                                       \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                               \
    } while (0)

/* mk_kernel_t is large (frame bitmap + queues): allocate it statically,
 * exactly as the bootloader integration will. */
static mk_kernel_t kernel;

static void step_count(void *arg)
{
    int *counter = (int *)arg;
    (*counter)++;
}

static mk_task_id_t crash_self_id;
static void step_crash_self(void *arg)
{
    int *counter = (int *)arg;
    (*counter)++;
    mk_task_crash(&kernel, crash_self_id);
}

/* ---- scheduler ------------------------------------------------------ */

static void test_round_robin_fairness(void)
{
    int counts[3] = {0, 0, 0};
    mk_task_id_t ids[3];
    int i;

    mk_init(&kernel);
    for (i = 0; i < 3; i++) {
        ids[i] = mk_task_create(&kernel, "rr", step_count, &counts[i], 0);
        CHECK(ids[i] >= 0);
    }
    for (i = 0; i < 300; i++) {
        CHECK(mk_schedule(&kernel) >= 0);
    }
    for (i = 0; i < 3; i++) {
        CHECK(counts[i] == 100);
        CHECK(mk_task_run_count(&kernel, ids[i]) == 100);
    }
}

static void test_priority(void)
{
    int low_count = 0;
    int high_count = 0;
    mk_task_id_t low;
    mk_task_id_t high;
    int i;

    mk_init(&kernel);
    low = mk_task_create(&kernel, "low", step_count, &low_count, 1);
    high = mk_task_create(&kernel, "high", step_count, &high_count, 5);
    CHECK(low >= 0 && high >= 0);
    for (i = 0; i < 10; i++) {
        CHECK(mk_schedule(&kernel) == high);
    }
    CHECK(high_count == 10);
    CHECK(low_count == 0);
    /* Once the high-priority task exits, the low one runs. */
    CHECK(mk_task_exit(&kernel, high) == MK_OK);
    CHECK(mk_schedule(&kernel) == low);
    CHECK(low_count == 1);
    /* Nothing ready once everything has exited. */
    CHECK(mk_task_exit(&kernel, low) == MK_OK);
    CHECK(mk_schedule(&kernel) == -1);
}

/* ---- IPC ------------------------------------------------------------ */

typedef struct {
    mk_task_id_t a;
    mk_task_id_t b;
    int endpoint;
    mk_cap_t send_cap; /* held by a */
    mk_cap_t recv_cap; /* held by b */
} ipc_fixture_t;

static void ipc_setup(ipc_fixture_t *f)
{
    static int dummy_a;
    static int dummy_b;
    mk_init(&kernel);
    f->a = mk_task_create(&kernel, "a", step_count, &dummy_a, 0);
    f->b = mk_task_create(&kernel, "b", step_count, &dummy_b, 0);
    f->endpoint = mk_endpoint_create(&kernel, f->b);
    f->send_cap = mk_cap_grant(&kernel, f->endpoint, f->a, MK_RIGHT_SEND);
    f->recv_cap = mk_cap_grant(&kernel, f->endpoint, f->b, MK_RIGHT_RECV);
    CHECK(f->a >= 0 && f->b >= 0 && f->endpoint >= 0);
    CHECK(f->send_cap > 0 && f->recv_cap > 0);
}

static void test_ipc_order(void)
{
    ipc_fixture_t f;
    char buf[MK_MSG_MAX];
    size_t len = 0;
    mk_task_id_t sender = -1;

    ipc_setup(&f);
    CHECK(mk_send(&kernel, f.a, f.send_cap, "one", 4) == MK_OK);
    CHECK(mk_send(&kernel, f.a, f.send_cap, "two", 4) == MK_OK);
    CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                  &len, &sender) == MK_OK);
    CHECK(len == 4 && strcmp(buf, "one") == 0 && sender == f.a);
    CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                  &len, &sender) == MK_OK);
    CHECK(len == 4 && strcmp(buf, "two") == 0 && sender == f.a);
}

static void test_ipc_blocking_recv_wakeup(void)
{
    ipc_fixture_t f;
    char buf[MK_MSG_MAX];
    size_t len = 0;

    ipc_setup(&f);
    CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                  &len, NULL) == MK_EWOULDBLOCK);
    CHECK(mk_task_state(&kernel, f.b) == MK_TASK_BLOCKED_RECV);
    /* Blocked task is not scheduled; the sender still is. */
    CHECK(mk_schedule(&kernel) == f.a);
    CHECK(mk_send(&kernel, f.a, f.send_cap, "wake", 5) == MK_OK);
    CHECK(mk_task_state(&kernel, f.b) == MK_TASK_READY);
    CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                  &len, NULL) == MK_OK);
    CHECK(len == 5 && strcmp(buf, "wake") == 0);
}

static void test_ipc_blocking_send_wakeup(void)
{
    ipc_fixture_t f;
    char buf[MK_MSG_MAX];
    size_t len = 0;
    int i;

    ipc_setup(&f);
    for (i = 0; i < MK_QUEUE_DEPTH; i++) {
        char msg[2];
        msg[0] = (char)('0' + i);
        msg[1] = '\0';
        CHECK(mk_send(&kernel, f.a, f.send_cap, msg, 2) == MK_OK);
    }
    /* Queue full: the next send blocks with its message parked. */
    CHECK(mk_send(&kernel, f.a, f.send_cap, "last", 5) ==
          MK_EWOULDBLOCK);
    CHECK(mk_task_state(&kernel, f.a) == MK_TASK_BLOCKED_SEND);
    /* One receive frees a slot; the pending send completes and the
     * sender wakes without being scheduled first. */
    CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                  &len, NULL) == MK_OK);
    CHECK(strcmp(buf, "0") == 0);
    CHECK(mk_task_state(&kernel, f.a) == MK_TASK_READY);
    CHECK(mk_task_last_result(&kernel, f.a) == MK_OK);
    for (i = 1; i < MK_QUEUE_DEPTH; i++) {
        CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                      &len, NULL) == MK_OK);
        CHECK(buf[0] == (char)('0' + i));
    }
    CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                  &len, NULL) == MK_OK);
    CHECK(strcmp(buf, "last") == 0);
}

static void test_ipc_timeout(void)
{
    ipc_fixture_t f;
    char buf[MK_MSG_MAX];
    size_t len = 0;
    int i;

    ipc_setup(&f);
    /* Zero timeout never blocks. */
    CHECK(mk_recv_timeout(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                          &len, NULL, 0) == MK_ETIMEOUT);
    CHECK(mk_task_state(&kernel, f.b) == MK_TASK_READY);
    /* Five-tick timeout expires exactly at the deadline. */
    CHECK(mk_recv_timeout(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                          &len, NULL, 5) == MK_EWOULDBLOCK);
    CHECK(mk_task_state(&kernel, f.b) == MK_TASK_BLOCKED_RECV);
    for (i = 0; i < 4; i++) {
        mk_tick(&kernel);
    }
    CHECK(mk_task_state(&kernel, f.b) == MK_TASK_BLOCKED_RECV);
    mk_tick(&kernel);
    CHECK(mk_task_state(&kernel, f.b) == MK_TASK_READY);
    CHECK(mk_task_last_result(&kernel, f.b) == MK_ETIMEOUT);
    CHECK(mk_ticks(&kernel) == 5);
}

static void test_capability_validation(void)
{
    ipc_fixture_t f;
    char buf[MK_MSG_MAX];
    size_t len = 0;
    mk_cap_t fresh;

    ipc_setup(&f);
    /* Garbage handles are rejected, never crash. */
    CHECK(mk_send(&kernel, f.a, 0, "x", 2) == MK_EBADHANDLE);
    CHECK(mk_send(&kernel, f.a, -7, "x", 2) == MK_EBADHANDLE);
    CHECK(mk_send(&kernel, f.a, 999999, "x", 2) == MK_EBADHANDLE);
    CHECK(mk_recv(&kernel, f.b, 424242, buf, sizeof(buf),
                  &len, NULL) == MK_EBADHANDLE);
    /* Wrong holder: b cannot use a's send capability. */
    CHECK(mk_send(&kernel, f.b, f.send_cap, "x", 2) == MK_EPERM);
    /* Wrong rights: a's send-only cap cannot receive, and vice versa. */
    CHECK(mk_recv(&kernel, f.a, f.send_cap, buf, sizeof(buf),
                  &len, NULL) == MK_EPERM);
    CHECK(mk_send(&kernel, f.b, f.recv_cap, "x", 2) == MK_EPERM);
    /* Oversized message rejected. */
    CHECK(mk_send(&kernel, f.a, f.send_cap, buf, MK_MSG_MAX + 1) ==
          MK_EMSGSIZE);
    /* Revoked handle is stale; a re-grant does not revive the copy. */
    CHECK(mk_cap_revoke(&kernel, f.send_cap) == MK_OK);
    CHECK(mk_send(&kernel, f.a, f.send_cap, "x", 2) == MK_EBADHANDLE);
    CHECK(mk_cap_revoke(&kernel, f.send_cap) == MK_EBADHANDLE);
    fresh = mk_cap_grant(&kernel, f.endpoint, f.a, MK_RIGHT_SEND);
    CHECK(fresh > 0 && fresh != f.send_cap);
    CHECK(mk_send(&kernel, f.a, f.send_cap, "x", 2) == MK_EBADHANDLE);
    CHECK(mk_send(&kernel, f.a, fresh, "ok", 3) == MK_OK);
    /* Receive buffer too small: message stays queued. */
    CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, 2, &len, NULL) ==
          MK_EMSGSIZE);
    CHECK(mk_recv(&kernel, f.b, f.recv_cap, buf, sizeof(buf),
                  &len, NULL) == MK_OK);
    CHECK(strcmp(buf, "ok") == 0);
    /* Bad grants. */
    CHECK(mk_cap_grant(&kernel, 99, f.a, MK_RIGHT_SEND) < 0);
    CHECK(mk_cap_grant(&kernel, f.endpoint, 99, MK_RIGHT_SEND) < 0);
    CHECK(mk_cap_grant(&kernel, f.endpoint, f.a, 0) < 0);
    CHECK(mk_cap_grant(&kernel, f.endpoint, f.a, 8) < 0);
}

/* ---- frame allocator ------------------------------------------------ */

static void test_frame_allocator(void)
{
    mk_mem_region_t regions[] = {
        /* Unaligned usable base rounds up: 0x101000..0x104000 = 3. */
        {0x100800, 4, MK_MEM_USABLE},
        {0x200000, 16, MK_MEM_RESERVED},
        {0x300000, 16, MK_MEM_ACPI_RECLAIM},
        {0x400000, 16, MK_MEM_ACPI_NVS},
        {0x500000, 16, MK_MEM_MMIO},
        {0x600000, 16, MK_MEM_LOADER},
        {0x700000, 2, MK_MEM_USABLE},
    };
    uint64_t frames[8];
    int i;

    mk_init(&kernel);
    CHECK(mk_frame_init(&kernel, regions, 7) == MK_OK);
    CHECK(mk_frames_free(&kernel) == 5);
    for (i = 0; i < 5; i++) {
        frames[i] = mk_frame_alloc(&kernel);
        CHECK(frames[i] != 0);
        CHECK((frames[i] & 0xfff) == 0);
        /* Only the two usable ranges may ever be handed out. */
        CHECK((frames[i] >= 0x101000 && frames[i] < 0x104000) ||
              (frames[i] >= 0x700000 && frames[i] < 0x702000));
    }
    CHECK(mk_frames_free(&kernel) == 0);
    CHECK(mk_frame_alloc(&kernel) == 0);
    /* Double free and foreign frees are rejected. */
    CHECK(mk_frame_free(&kernel, frames[0]) == MK_OK);
    CHECK(mk_frame_free(&kernel, frames[0]) == MK_EINVAL);
    CHECK(mk_frame_free(&kernel, 0x200000) == MK_EINVAL); /* reserved */
    CHECK(mk_frame_free(&kernel, 0x300000) == MK_EINVAL); /* ACPI */
    CHECK(mk_frame_free(&kernel, frames[1] + 0x800) == MK_EINVAL);
    CHECK(mk_frames_free(&kernel) == 1);
    CHECK(mk_frame_alloc(&kernel) == frames[0]);
}

static void test_frame_allocator_null_frame(void)
{
    mk_mem_region_t regions[] = {
        {0, 2, MK_MEM_USABLE},
    };
    mk_init(&kernel);
    CHECK(mk_frame_init(&kernel, regions, 1) == MK_OK);
    /* Frame 0 is reserved so 0 can signal allocation failure. */
    CHECK(mk_frames_free(&kernel) == 1);
    CHECK(mk_frame_alloc(&kernel) == 0x1000);
    CHECK(mk_frame_alloc(&kernel) == 0);
    CHECK(mk_frame_free(&kernel, 0) == MK_EINVAL);
}

/* ---- crash isolation ------------------------------------------------- */

static void test_crash_isolation_and_restart(void)
{
    int good_count = 0;
    int bad_count = 0;
    mk_task_id_t good;
    mk_task_id_t bad;
    int i;

    mk_init(&kernel);
    good = mk_task_create(&kernel, "good", step_count, &good_count, 0);
    bad = mk_task_create(&kernel, "bad", step_crash_self, &bad_count, 0);
    crash_self_id = bad;
    CHECK(good >= 0 && bad >= 0);
    CHECK(strcmp(mk_task_name(&kernel, good), "good") == 0);

    for (i = 0; i < 20; i++) {
        CHECK(mk_schedule(&kernel) >= 0);
    }
    /* The crashed server ran once, crashed, and stayed down; the other
     * task kept being scheduled the whole time. */
    CHECK(bad_count == 1);
    CHECK(mk_task_state(&kernel, bad) == MK_TASK_CRASHED);
    CHECK(good_count == 19);
    /* Restart brings it back; it crashes again on its next step and
     * the kernel still does not care. */
    CHECK(mk_task_restart(&kernel, bad) == MK_OK);
    CHECK(mk_task_state(&kernel, bad) == MK_TASK_READY);
    for (i = 0; i < 4; i++) {
        CHECK(mk_schedule(&kernel) >= 0);
    }
    CHECK(bad_count == 2);
    CHECK(mk_task_state(&kernel, bad) == MK_TASK_CRASHED);
    CHECK(good_count > 19);
    /* Invalid restarts / ids. */
    CHECK(mk_task_restart(&kernel, good) == MK_EINVAL);
    CHECK(mk_task_state(&kernel, 99) == -1);
    CHECK(mk_task_name(&kernel, 99) == NULL);
}

/* ---- BOOTNEXT serialization ------------------------------------------ */

static void fill_chainload(bootnext_t *bn)
{
    memset(bn, 0, sizeof(*bn));
    bn->version = 1;
    bn->action = BN_ACTION_CHAINLOAD;
    strcpy(bn->label, "Windows Boot Manager");
    strcpy(bn->vendor, "Microsoft");
    strcpy(bn->esp_guid, "12345678-1234-1234-1234-123456789abc");
    strcpy(bn->volume_label, "SYSTEM");
    strcpy(bn->loader, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
}

static void test_bootnext_roundtrip_chainload(void)
{
    bootnext_t bn;
    bootnext_t parsed;
    char json[BN_MAX_JSON + 1];
    size_t len = 0;

    fill_chainload(&bn);
    CHECK(bn_serialize(&bn, json, sizeof(json), &len) == BN_OK);
    CHECK(len == strlen(json));
    /* Backslashes are JSON-escaped in the file. */
    CHECK(strstr(json, "\\\\EFI\\\\Microsoft\\\\Boot\\\\bootmgfw.efi") !=
          NULL);
    CHECK(bn_parse(json, len, &parsed) == BN_OK);
    CHECK(parsed.version == 1);
    CHECK(parsed.action == BN_ACTION_CHAINLOAD);
    CHECK(strcmp(parsed.label, "Windows Boot Manager") == 0);
    CHECK(strcmp(parsed.vendor, "Microsoft") == 0);
    CHECK(strcmp(parsed.esp_guid, bn.esp_guid) == 0);
    CHECK(strcmp(parsed.volume_label, "SYSTEM") == 0);
    CHECK(strcmp(parsed.loader,
                 "\\EFI\\Microsoft\\Boot\\bootmgfw.efi") == 0);
    CHECK(parsed.cmdline[0] == '\0');
    CHECK(parsed.initrd_count == 0);
}

static void test_bootnext_roundtrip_linux_direct(void)
{
    bootnext_t bn;
    bootnext_t parsed;
    char json[BN_MAX_JSON + 1];
    size_t len = 0;

    memset(&bn, 0, sizeof(bn));
    bn.version = 1;
    bn.action = BN_ACTION_LINUX_DIRECT;
    strcpy(bn.label, "Arch (direct)");
    strcpy(bn.vendor, "arch");
    strcpy(bn.loader, "\\EFI\\Linux\\arch-linux.efi");
    strcpy(bn.cmdline,
           "root=UUID=aaaa-bbbb rw quiet initrd=\\initramfs-linux.img");
    strcpy(bn.initrd[0], "\\intel-ucode.img");
    strcpy(bn.initrd[1], "\\initramfs-linux.img");
    bn.initrd_count = 2;

    CHECK(bn_serialize(&bn, json, sizeof(json), &len) == BN_OK);
    CHECK(bn_parse(json, len, &parsed) == BN_OK);
    CHECK(parsed.action == BN_ACTION_LINUX_DIRECT);
    CHECK(strcmp(parsed.label, "Arch (direct)") == 0);
    CHECK(strcmp(parsed.loader, "\\EFI\\Linux\\arch-linux.efi") == 0);
    /* Cmdline preserved verbatim, backslash included. */
    CHECK(strcmp(parsed.cmdline, bn.cmdline) == 0);
    CHECK(parsed.initrd_count == 2);
    CHECK(strcmp(parsed.initrd[0], "\\intel-ucode.img") == 0);
    CHECK(strcmp(parsed.initrd[1], "\\initramfs-linux.img") == 0);
}

static void test_bootnext_serialize_rejects(void)
{
    bootnext_t bn;
    char json[BN_MAX_JSON + 1];
    char tiny[16];
    size_t len = 0;

    fill_chainload(&bn);
    bn.version = 2;
    CHECK(bn_serialize(&bn, json, sizeof(json), &len) == BN_EINVAL);
    fill_chainload(&bn);
    bn.action = 9;
    CHECK(bn_serialize(&bn, json, sizeof(json), &len) == BN_EINVAL);
    fill_chainload(&bn);
    strcpy(bn.loader, "EFI\\Microsoft\\Boot\\bootmgfw.efi");
    CHECK(bn_serialize(&bn, json, sizeof(json), &len) == BN_EINVAL);
    fill_chainload(&bn);
    bn.initrd_count = 1;
    strcpy(bn.initrd[0], "relative.img");
    CHECK(bn_serialize(&bn, json, sizeof(json), &len) == BN_EINVAL);
    fill_chainload(&bn);
    CHECK(bn_serialize(&bn, tiny, sizeof(tiny), &len) == BN_ENOSPC);
    CHECK(bn_serialize(NULL, json, sizeof(json), &len) == BN_EINVAL);
    CHECK(bn_serialize(&bn, NULL, sizeof(json), &len) == BN_EINVAL);
}

static void expect_parse_fail(const char *json)
{
    bootnext_t parsed;
    CHECK(bn_parse(json, strlen(json), &parsed) != BN_OK);
}

static void test_bootnext_parse_rejects(void)
{
    bootnext_t parsed;
    static char big[BN_MAX_JSON + 64];
    char long_label[BN_MAX_JSON];
    size_t i;

    expect_parse_fail("");
    expect_parse_fail("{");
    expect_parse_fail("not json");
    expect_parse_fail("{}");
    /* Unknown version. */
    expect_parse_fail("{\"version\":2,\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"}");
    expect_parse_fail("{\"version\":0,\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"}");
    expect_parse_fail("{\"version\":01,\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"}");
    expect_parse_fail("{\"version\":\"1\",\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"}");
    /* Unknown action. */
    expect_parse_fail("{\"version\":1,\"action\":\"reboot\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"}");
    /* Missing loader / action / version. */
    expect_parse_fail("{\"version\":1,\"action\":\"chainload\"}");
    expect_parse_fail("{\"version\":1,\"loader\":\"\\\\EFI\\\\x.efi\"}");
    expect_parse_fail("{\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"}");
    /* Duplicate key. */
    expect_parse_fail("{\"version\":1,\"version\":1,"
                      "\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"}");
    /* Unknown key (strict v1). */
    expect_parse_fail("{\"version\":1,\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\",\"extra\":1}");
    /* Trailing garbage and trailing comma. */
    expect_parse_fail("{\"version\":1,\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"} garbage");
    expect_parse_fail("{\"version\":1,\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\",}");
    /* Malformed escape and unescaped control character. */
    expect_parse_fail("{\"version\":1,\"action\":\"chainload\","
                      "\"loader\":\"\\\\EFI\\\\x\\q.efi\"}");
    expect_parse_fail("{\"version\":1,\"action\":\"chainload\","
                      "\"label\":\"bad\nlabel\","
                      "\"loader\":\"\\\\EFI\\\\x.efi\"}");
    /* Loader / initrd not absolute EFI paths. */
    expect_parse_fail("{\"version\":1,\"action\":\"chainload\","
                      "\"loader\":\"EFI/x.efi\"}");
    expect_parse_fail("{\"version\":1,\"action\":\"linux-direct\","
                      "\"loader\":\"\\\\vmlinuz.efi\","
                      "\"initrd\":[\"initrd.img\"]}");
    /* Too many initrd entries. */
    expect_parse_fail("{\"version\":1,\"action\":\"linux-direct\","
                      "\"loader\":\"\\\\vmlinuz.efi\",\"initrd\":["
                      "\"\\\\a\",\"\\\\b\",\"\\\\c\",\"\\\\d\","
                      "\"\\\\e\"]}");
    /* Oversized input. */
    memset(big, ' ', sizeof(big));
    memcpy(big, "{\"version\":1}", 13);
    CHECK(bn_parse(big, BN_MAX_JSON + 1, &parsed) != BN_OK);
    /* Oversized field (label longer than BN_LABEL_MAX). */
    strcpy(long_label, "{\"version\":1,\"action\":\"chainload\","
                       "\"label\":\"");
    i = strlen(long_label);
    memset(long_label + i, 'x', BN_LABEL_MAX + 10);
    strcpy(long_label + i + BN_LABEL_MAX + 10,
           "\",\"loader\":\"\\\\EFI\\\\x.efi\"}");
    expect_parse_fail(long_label);
    /* Whitespace around a valid document is fine. */
    CHECK(bn_parse("  { \"version\" : 1 , \"action\" : \"chainload\" ,"
                   " \"loader\" : \"\\\\EFI\\\\x.efi\" }  ",
                   strlen("  { \"version\" : 1 , \"action\" : "
                          "\"chainload\" , \"loader\" : "
                          "\"\\\\EFI\\\\x.efi\" }  "),
                   &parsed) == BN_OK);
    CHECK(strcmp(parsed.loader, "\\EFI\\x.efi") == 0);
}

/* ---- BOOTNEXT delete-before-boot state machine ----------------------- */

typedef struct {
    int exists;
    char content[8192];
    size_t content_len;
    int read_fails;
    int delete_fails;
    int verify_fails;
    int boot_fails;
    int boot_calls;
    bootnext_t booted;
    char order[64]; /* R=read D=delete V=verify B=boot */
    size_t order_len;
} mock_fs_t;

static void mock_record(mock_fs_t *m, char what)
{
    if (m->order_len + 1 < sizeof(m->order)) {
        m->order[m->order_len++] = what;
        m->order[m->order_len] = '\0';
    }
}

static int mock_read(void *ctx, char *buf, size_t cap, size_t *out_len)
{
    mock_fs_t *m = (mock_fs_t *)ctx;
    size_t n;
    mock_record(m, 'R');
    if (!m->exists) {
        return 1;
    }
    if (m->read_fails) {
        return -1;
    }
    n = m->content_len < cap ? m->content_len : cap;
    memcpy(buf, m->content, n);
    *out_len = m->content_len; /* true size, even when over cap */
    return 0;
}

static int mock_delete(void *ctx)
{
    mock_fs_t *m = (mock_fs_t *)ctx;
    mock_record(m, 'D');
    if (m->delete_fails) {
        return -1;
    }
    m->exists = 0;
    return 0;
}

static int mock_verify(void *ctx)
{
    mock_fs_t *m = (mock_fs_t *)ctx;
    mock_record(m, 'V');
    if (m->verify_fails || m->exists) {
        return -1;
    }
    return 0;
}

static int mock_boot(void *ctx, const bootnext_t *bn)
{
    mock_fs_t *m = (mock_fs_t *)ctx;
    mock_record(m, 'B');
    m->boot_calls++;
    m->booted = *bn;
    return m->boot_fails ? -1 : 0;
}

static const bn_ops_t mock_ops = {
    mock_read, mock_delete, mock_verify, mock_boot
};

static void mock_with_valid_file(mock_fs_t *m)
{
    bootnext_t bn;
    size_t len = 0;
    memset(m, 0, sizeof(*m));
    fill_chainload(&bn);
    bn_serialize(&bn, m->content, sizeof(m->content), &len);
    m->content_len = len;
    m->exists = 1;
}

static void test_bn_process_happy_and_one_shot(void)
{
    mock_fs_t m;
    bootnext_t parsed;
    char err[128];

    mock_with_valid_file(&m);
    CHECK(bn_process(&m, &mock_ops, &parsed, err, sizeof(err)) ==
          BN_BOOTED);
    /* Exact order: read, delete, verify gone, then boot. */
    CHECK(strcmp(m.order, "RDVB") == 0);
    CHECK(m.exists == 0);
    CHECK(m.boot_calls == 1);
    CHECK(strcmp(m.booted.loader,
                 "\\EFI\\Microsoft\\Boot\\bootmgfw.efi") == 0);
    CHECK(strcmp(parsed.label, "Windows Boot Manager") == 0);
    /* One-shot: the next boot finds no file and shows the menu. */
    CHECK(bn_process(&m, &mock_ops, &parsed, err, sizeof(err)) ==
          BN_NONE);
    CHECK(strcmp(m.order, "RDVBR") == 0);
    CHECK(m.boot_calls == 1);
}

static void test_bn_process_no_file(void)
{
    mock_fs_t m;
    char err[128];
    memset(&m, 0, sizeof(m));
    CHECK(bn_process(&m, &mock_ops, NULL, err, sizeof(err)) == BN_NONE);
    CHECK(strcmp(m.order, "R") == 0);
    CHECK(m.boot_calls == 0);
}

static void test_bn_process_delete_failure_never_boots(void)
{
    mock_fs_t m;
    char err[128];

    mock_with_valid_file(&m);
    m.delete_fails = 1;
    CHECK(bn_process(&m, &mock_ops, NULL, err, sizeof(err)) ==
          BN_DELETE_FAILED);
    CHECK(m.boot_calls == 0);
    CHECK(strchr(m.order, 'B') == NULL);
    CHECK(err[0] != '\0');

    /* Delete reports success but the file is still there on verify. */
    mock_with_valid_file(&m);
    m.verify_fails = 1;
    CHECK(bn_process(&m, &mock_ops, NULL, err, sizeof(err)) ==
          BN_DELETE_FAILED);
    CHECK(strcmp(m.order, "RDV") == 0);
    CHECK(m.boot_calls == 0);
}

static void test_bn_process_invalid_deleted_no_boot(void)
{
    mock_fs_t m;
    char err[128];

    memset(&m, 0, sizeof(m));
    strcpy(m.content, "{\"version\":99}");
    m.content_len = strlen(m.content);
    m.exists = 1;
    CHECK(bn_process(&m, &mock_ops, NULL, err, sizeof(err)) ==
          BN_INVALID_DELETED);
    CHECK(strcmp(m.order, "RDV") == 0);
    CHECK(m.exists == 0);
    CHECK(m.boot_calls == 0);

    /* Oversized file: same handling. */
    memset(&m, 0, sizeof(m));
    memset(m.content, 'x', 5000);
    m.content_len = 5000;
    m.exists = 1;
    CHECK(bn_process(&m, &mock_ops, NULL, err, sizeof(err)) ==
          BN_INVALID_DELETED);
    CHECK(m.exists == 0);
    CHECK(m.boot_calls == 0);
}

static void test_bn_process_boot_failure_no_loop(void)
{
    mock_fs_t m;
    char err[128];

    mock_with_valid_file(&m);
    m.boot_fails = 1;
    CHECK(bn_process(&m, &mock_ops, NULL, err, sizeof(err)) ==
          BN_BOOT_FAILED);
    CHECK(strcmp(m.order, "RDVB") == 0);
    CHECK(m.exists == 0); /* already deleted: cannot reboot-loop */
    CHECK(bn_process(&m, &mock_ops, NULL, err, sizeof(err)) == BN_NONE);
    CHECK(m.boot_calls == 1);
}

static void test_bn_process_read_error(void)
{
    mock_fs_t m;
    char err[128];

    mock_with_valid_file(&m);
    m.read_fails = 1;
    CHECK(bn_process(&m, &mock_ops, NULL, err, sizeof(err)) ==
          BN_READ_ERROR);
    CHECK(strcmp(m.order, "R") == 0); /* no delete, no boot */
    CHECK(m.exists == 1);
    CHECK(m.boot_calls == 0);
}

int main(void)
{
    test_round_robin_fairness();
    test_priority();
    test_ipc_order();
    test_ipc_blocking_recv_wakeup();
    test_ipc_blocking_send_wakeup();
    test_ipc_timeout();
    test_capability_validation();
    test_frame_allocator();
    test_frame_allocator_null_frame();
    test_crash_isolation_and_restart();
    test_bootnext_roundtrip_chainload();
    test_bootnext_roundtrip_linux_direct();
    test_bootnext_serialize_rejects();
    test_bootnext_parse_rejects();
    test_bn_process_happy_and_one_shot();
    test_bn_process_no_file();
    test_bn_process_delete_failure_never_boots();
    test_bn_process_invalid_deleted_no_boot();
    test_bn_process_boot_failure_no_loop();
    test_bn_process_read_error();

    printf("%d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("ALL TESTS PASSED\n");
        return 0;
    }
    return 1;
}
