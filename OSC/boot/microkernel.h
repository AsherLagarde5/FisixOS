/*
 * FisixOS bootloader microkernel core.
 *
 * This header describes only the microkernel core: scheduler, IPC
 * endpoints, capability handles, a physical frame allocator, and task
 * create/exit/crash/restart.  Console, input, storage, menu and terminal
 * code are NOT part of the core.  The integration layer registers those
 * as separate server tasks (created with mk_task_create) that talk to
 * each other exclusively through mk_send()/mk_recv() on capability
 * handles, so a crashed server task can be reported and restarted
 * without taking the core down.
 *
 * Execution model (v1, stated honestly):
 *   A task function is a step function.  mk_schedule() picks one READY
 *   task and calls its step function once; that call is one quantum.
 *   On hardware the timer interrupt calls mk_tick() and the main loop
 *   calls mk_schedule(); this gives timer-driven round-robin between
 *   step boundaries, but it is NOT a full preemptive context switch:
 *   a task that never returns from its step function (or never blocks
 *   on IPC) cannot be preempted in v1, so server tasks must do a
 *   bounded amount of work per step and yield at IPC/step boundaries.
 *   The task table already carries state, priority, run counts and
 *   blocked-on information, so a later version can replace the step
 *   call with a real saved-register context switch without changing
 *   the IPC/capability API.
 *
 * Freestanding: only <stdint.h> and <stddef.h> are used.  The caller
 * allocates mk_kernel_t statically (it is large: it contains the frame
 * bitmap and the endpoint queues); there is no malloc anywhere.
 */
#ifndef FISIX_BOOT_MICROKERNEL_H
#define FISIX_BOOT_MICROKERNEL_H

#include <stddef.h>
#include <stdint.h>

#define MK_MAX_TASKS 16
#define MK_MAX_ENDPOINTS 16
#define MK_MSG_MAX 256
#define MK_QUEUE_DEPTH 8

/* Maximum capability slots handed out at once. */
#define MK_MAX_CAPS 64
/* Task names are copied into the task table, truncated to this size. */
#define MK_TASK_NAME_MAX 32
/*
 * Frame allocator capacity: a static bitmap of MK_MAX_FRAMES bits lives
 * inside mk_kernel_t.  2^20 frames of 4 KiB cover 4 GiB of usable RAM.
 * Usable memory beyond this cap is ignored safely (never handed out),
 * as are usable regions beyond MK_MAX_FRAME_SEGMENTS disjoint segments.
 */
#define MK_MAX_FRAMES (1u << 20)
#define MK_MAX_FRAME_SEGMENTS 64
#define MK_FRAME_SIZE 4096u

typedef int mk_task_id_t;
/*
 * Capability handle: an opaque int encoding a capability slot plus a
 * generation counter.  Revoking a capability (or reusing its slot)
 * bumps the generation, so a stale copy of the handle is rejected.
 * 0 and negative values are never valid handles.
 */
typedef int mk_cap_t;

enum mk_task_state {
    MK_TASK_UNUSED = 0,
    MK_TASK_READY,
    MK_TASK_RUNNING,
    MK_TASK_BLOCKED_SEND,
    MK_TASK_BLOCKED_RECV,
    MK_TASK_EXITED,
    MK_TASK_CRASHED
};

enum mk_rights {
    MK_RIGHT_SEND = 1,
    MK_RIGHT_RECV = 2
};

/* Error codes returned by the int-returning entry points. */
#define MK_OK 0
#define MK_EINVAL (-1)
#define MK_EBADHANDLE (-2)
#define MK_EPERM (-3)
#define MK_EWOULDBLOCK (-4)
#define MK_ETIMEOUT (-5)
#define MK_ENOSPC (-6)
#define MK_EMSGSIZE (-7)

typedef void (*mk_task_fn)(void *arg);

/* ---- Physical frame allocator ------------------------------------- */

/*
 * One memory-map region as mapped by the caller from the UEFI memory
 * map.  Only MK_MEM_USABLE regions are ever handed out; reserved, ACPI
 * (reclaim and NVS), MMIO and loader regions are never allocated, even
 * if they overlap a usable region listed earlier (the caller is
 * responsible for presenting a non-overlapping map, as UEFI does).
 */
typedef struct {
    uint64_t base;
    uint64_t pages; /* number of 4 KiB pages */
    uint32_t type;  /* enum mk_mem_type */
} mk_mem_region_t;

enum mk_mem_type {
    MK_MEM_USABLE = 0,
    MK_MEM_RESERVED = 1,
    MK_MEM_ACPI_RECLAIM = 2,
    MK_MEM_ACPI_NVS = 3,
    MK_MEM_MMIO = 4,
    MK_MEM_LOADER = 5
};

/* ---- Internal tables (exposed only so mk_kernel_t can be static) -- */

typedef struct {
    mk_task_id_t sender;
    size_t len;
    uint8_t data[MK_MSG_MAX];
} mk_message_t;

typedef struct {
    int in_use;
    mk_task_id_t owner;
    int head;
    int tail;
    int count;
    mk_message_t queue[MK_QUEUE_DEPTH];
} mk_endpoint_t;

typedef struct {
    int in_use;
    int endpoint;
    mk_task_id_t holder;
    int rights;
    uint32_t generation;
} mk_cap_slot_t;

typedef struct {
    int in_use;
    char name[MK_TASK_NAME_MAX];
    mk_task_fn fn;
    void *arg;
    int priority; /* higher runs first; round-robin within a priority */
    enum mk_task_state state;
    int run_count;
    int last_result; /* last IPC/scheduler result, e.g. MK_ETIMEOUT */
    /* Blocked-on bookkeeping for IPC wakeup and timeouts. */
    int blocked_endpoint;      /* -1 when not blocked on IPC */
    uint64_t deadline;         /* tick deadline, UINT64_MAX = none */
    int has_pending_send;      /* a BLOCKED_SEND message waits below */
    mk_cap_t pending_cap;
    size_t pending_len;
    uint8_t pending_data[MK_MSG_MAX];
} mk_task_t;

typedef struct {
    uint64_t base;      /* page-aligned physical base */
    uint32_t frames;    /* frames in this segment */
    uint32_t start;     /* first bitmap index of this segment */
} mk_frame_segment_t;

typedef struct {
    mk_task_t tasks[MK_MAX_TASKS];
    mk_endpoint_t endpoints[MK_MAX_ENDPOINTS];
    mk_cap_slot_t caps[MK_MAX_CAPS];

    mk_frame_segment_t segments[MK_MAX_FRAME_SEGMENTS];
    int segment_count;
    uint32_t total_frames;
    uint32_t free_frames;
    uint8_t frame_bitmap[MK_MAX_FRAMES / 8]; /* 1 bit per frame, 1=used */

    uint64_t ticks;
    mk_task_id_t current;   /* task inside its step fn, else -1 */
    int rr_cursor;          /* last task index run, for round-robin */
    uint64_t switches;      /* total quanta dispatched */
    uint64_t messages;      /* total messages enqueued */
} mk_kernel_t;

/* ---- Core API ------------------------------------------------------ */

/* Zero all kernel state.  Call before anything else. */
void mk_init(mk_kernel_t *k);

/*
 * Build the frame allocator from a caller-mapped memory map.  Unaligned
 * usable bases round up to the next frame; a usable region containing
 * physical address 0 has frame 0 reserved so mk_frame_alloc() can use
 * 0 as its failure value.  Returns MK_OK or MK_EINVAL.
 */
int mk_frame_init(mk_kernel_t *k, const mk_mem_region_t *regions, int count);
/* Physical address of one 4 KiB frame, or 0 when none is free. */
uint64_t mk_frame_alloc(mk_kernel_t *k);
/* MK_OK, or MK_EINVAL for unaligned/out-of-range/double free. */
int mk_frame_free(mk_kernel_t *k, uint64_t addr);
uint64_t mk_frames_free(const mk_kernel_t *k);

/*
 * Create a task in MK_TASK_READY.  name may be NULL.  Returns the task
 * id (>= 0) or a negative error (MK_ENOSPC when the table is full).
 */
mk_task_id_t mk_task_create(mk_kernel_t *k, const char *name,
                            mk_task_fn fn, void *arg, int priority);
/* Mark a task exited; it is never scheduled again until restarted. */
int mk_task_exit(mk_kernel_t *k, mk_task_id_t id);
/*
 * Mark a task crashed (e.g. a server faulted).  The kernel and all
 * other tasks keep running; queued messages and capabilities survive
 * so the task can be restarted with mk_task_restart().
 */
int mk_task_crash(mk_kernel_t *k, mk_task_id_t id);
/* Bring an EXITED or CRASHED task back to READY. */
int mk_task_restart(mk_kernel_t *k, mk_task_id_t id);
const char *mk_task_name(const mk_kernel_t *k, mk_task_id_t id);
/* enum mk_task_state, or -1 for an invalid id. */
int mk_task_state(const mk_kernel_t *k, mk_task_id_t id);
int mk_task_run_count(const mk_kernel_t *k, mk_task_id_t id);
/* Last recorded result for the task (e.g. MK_ETIMEOUT after a
 * timed-out receive wakes it), or MK_EINVAL for an invalid id. */
int mk_task_last_result(const mk_kernel_t *k, mk_task_id_t id);

/*
 * Create an IPC endpoint owned by a task.  Returns the endpoint id
 * (>= 0) or a negative error.  Owning an endpoint grants no rights by
 * itself; rights come only from capability handles.
 */
int mk_endpoint_create(mk_kernel_t *k, mk_task_id_t owner);
/*
 * Grant holder a capability for endpoint with the given rights
 * (MK_RIGHT_SEND and/or MK_RIGHT_RECV).  Returns a handle > 0, or a
 * negative error.
 */
mk_cap_t mk_cap_grant(mk_kernel_t *k, int endpoint,
                      mk_task_id_t holder, int rights);
/* Revoke a capability; every copy of the handle becomes stale. */
int mk_cap_revoke(mk_kernel_t *k, mk_cap_t cap);

/*
 * Send one message (len <= MK_MSG_MAX) through a SEND capability held
 * by `from`.  If the endpoint queue is full the message is stored as
 * the sender's pending send, the sender becomes MK_TASK_BLOCKED_SEND
 * and MK_EWOULDBLOCK is returned; the pending send is enqueued and the
 * sender woken as soon as a receive frees a queue slot.  A successful
 * enqueue wakes one blocked receiver on the endpoint.
 */
int mk_send(mk_kernel_t *k, mk_task_id_t from, mk_cap_t cap,
            const void *data, size_t len);
/*
 * Receive one message through a RECV capability held by `to`.  On an
 * empty queue the receiver becomes MK_TASK_BLOCKED_RECV and
 * MK_EWOULDBLOCK is returned; the next send wakes it and it retries
 * the receive on its next step.  If cap_len is smaller than the queued
 * message, MK_EMSGSIZE is returned and the message stays queued.
 * out_len/out_sender may be NULL.
 */
int mk_recv(mk_kernel_t *k, mk_task_id_t to, mk_cap_t cap,
            void *buf, size_t cap_len, size_t *out_len,
            mk_task_id_t *out_sender);
/*
 * Like mk_recv, but a blocked receiver wakes after timeout_ticks
 * mk_tick() calls with mk_task_last_result() == MK_ETIMEOUT.
 * timeout_ticks == 0 never blocks: empty queue returns MK_ETIMEOUT.
 */
int mk_recv_timeout(mk_kernel_t *k, mk_task_id_t to, mk_cap_t cap,
                    void *buf, size_t cap_len, size_t *out_len,
                    mk_task_id_t *out_sender, uint64_t timeout_ticks);

/*
 * Run one quantum: first complete any pending sends / wake receivers
 * that can now proceed, then pick the next READY task (highest
 * priority first, round-robin within a priority), call its step
 * function once, and return its id.  Returns -1 when no task is READY.
 * A task that blocks, exits or crashes during its step keeps that
 * state; otherwise it returns to READY.
 */
int mk_schedule(mk_kernel_t *k);
/* Advance time one tick; expired receive waiters wake with MK_ETIMEOUT. */
void mk_tick(mk_kernel_t *k);
uint64_t mk_ticks(const mk_kernel_t *k);

#endif /* FISIX_BOOT_MICROKERNEL_H */
