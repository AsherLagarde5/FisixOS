/*
 * FisixOS bootloader microkernel core implementation.
 *
 * Freestanding: no libc string/memory functions, no allocation.  All
 * state lives in the caller-allocated mk_kernel_t.  See microkernel.h
 * for the architecture (core vs. IPC server tasks) and the honest v1
 * step-function execution model.
 */
#include "microkernel.h"

/* ---- tiny local helpers (no libc) ---------------------------------- */

static void mk_zero(void *dst, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    size_t i;
    for (i = 0; i < len; i++) {
        d[i] = 0;
    }
}

static void mk_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;
    for (i = 0; i < len; i++) {
        d[i] = s[i];
    }
}

static int task_valid(const mk_kernel_t *k, mk_task_id_t id)
{
    return k != NULL && id >= 0 && id < MK_MAX_TASKS &&
           k->tasks[id].in_use;
}

static int task_live(const mk_kernel_t *k, mk_task_id_t id)
{
    if (!task_valid(k, id)) {
        return 0;
    }
    return k->tasks[id].state != MK_TASK_EXITED &&
           k->tasks[id].state != MK_TASK_CRASHED &&
           k->tasks[id].state != MK_TASK_UNUSED;
}

/* ---- init ----------------------------------------------------------- */

void mk_init(mk_kernel_t *k)
{
    int i;
    if (k == NULL) {
        return;
    }
    mk_zero(k, sizeof(*k));
    for (i = 0; i < MK_MAX_TASKS; i++) {
        k->tasks[i].state = MK_TASK_UNUSED;
        k->tasks[i].blocked_endpoint = -1;
        k->tasks[i].deadline = UINT64_MAX;
    }
    k->current = -1;
    k->rr_cursor = -1;
}

/* ---- frame allocator ------------------------------------------------ */

int mk_frame_init(mk_kernel_t *k, const mk_mem_region_t *regions, int count)
{
    int i;

    if (k == NULL || count < 0 || (count > 0 && regions == NULL)) {
        return MK_EINVAL;
    }
    k->segment_count = 0;
    k->total_frames = 0;
    k->free_frames = 0;
    mk_zero(k->frame_bitmap, sizeof(k->frame_bitmap));

    for (i = 0; i < count; i++) {
        uint64_t base;
        uint64_t end;
        uint64_t frames;
        mk_frame_segment_t *seg;

        if (regions[i].type != MK_MEM_USABLE) {
            continue; /* reserved/ACPI/MMIO/loader: never handed out */
        }
        if (regions[i].pages == 0) {
            continue;
        }
        /* Round the base up and the end down to frame boundaries. */
        base = (regions[i].base + (MK_FRAME_SIZE - 1u)) &
               ~(uint64_t)(MK_FRAME_SIZE - 1u);
        if (base < regions[i].base) {
            continue; /* overflowed past the top of the address space */
        }
        end = regions[i].base + regions[i].pages * MK_FRAME_SIZE;
        if (end < regions[i].base) {
            end = UINT64_MAX & ~(uint64_t)(MK_FRAME_SIZE - 1u);
        } else {
            end &= ~(uint64_t)(MK_FRAME_SIZE - 1u);
        }
        if (end <= base) {
            continue;
        }
        frames = (end - base) / MK_FRAME_SIZE;

        if (k->segment_count >= MK_MAX_FRAME_SEGMENTS) {
            continue; /* beyond segment cap: ignored safely */
        }
        if (k->total_frames >= MK_MAX_FRAMES) {
            continue; /* beyond bitmap cap: ignored safely */
        }
        if (frames > (uint64_t)(MK_MAX_FRAMES - k->total_frames)) {
            frames = MK_MAX_FRAMES - k->total_frames;
        }
        seg = &k->segments[k->segment_count];
        seg->base = base;
        seg->frames = (uint32_t)frames;
        seg->start = k->total_frames;
        k->segment_count++;
        k->total_frames += (uint32_t)frames;
        k->free_frames += (uint32_t)frames;

        /* Frame 0 stays reserved so 0 can mean "allocation failed". */
        if (base == 0 && frames > 0) {
            k->frame_bitmap[seg->start / 8] |=
                (uint8_t)(1u << (seg->start % 8));
            k->free_frames--;
        }
    }
    return MK_OK;
}

uint64_t mk_frame_alloc(mk_kernel_t *k)
{
    uint32_t idx;
    int s;

    if (k == NULL || k->free_frames == 0) {
        return 0;
    }
    for (idx = 0; idx < k->total_frames; idx++) {
        if ((k->frame_bitmap[idx / 8] & (uint8_t)(1u << (idx % 8))) == 0) {
            break;
        }
    }
    if (idx >= k->total_frames) {
        return 0;
    }
    k->frame_bitmap[idx / 8] |= (uint8_t)(1u << (idx % 8));
    k->free_frames--;
    for (s = 0; s < k->segment_count; s++) {
        const mk_frame_segment_t *seg = &k->segments[s];
        if (idx >= seg->start && idx < seg->start + seg->frames) {
            return seg->base +
                   (uint64_t)(idx - seg->start) * MK_FRAME_SIZE;
        }
    }
    return 0; /* unreachable: every index belongs to a segment */
}

int mk_frame_free(mk_kernel_t *k, uint64_t addr)
{
    int s;

    if (k == NULL || (addr & (MK_FRAME_SIZE - 1u)) != 0) {
        return MK_EINVAL;
    }
    for (s = 0; s < k->segment_count; s++) {
        const mk_frame_segment_t *seg = &k->segments[s];
        uint64_t seg_end = seg->base + (uint64_t)seg->frames * MK_FRAME_SIZE;
        if (addr >= seg->base && addr < seg_end) {
            uint32_t idx = seg->start +
                           (uint32_t)((addr - seg->base) / MK_FRAME_SIZE);
            uint8_t bit = (uint8_t)(1u << (idx % 8));
            if ((k->frame_bitmap[idx / 8] & bit) == 0) {
                return MK_EINVAL; /* double free */
            }
            if (addr == 0) {
                return MK_EINVAL; /* the reserved null frame */
            }
            k->frame_bitmap[idx / 8] &= (uint8_t)~bit;
            k->free_frames++;
            return MK_OK;
        }
    }
    return MK_EINVAL; /* not a frame this allocator handed out */
}

uint64_t mk_frames_free(const mk_kernel_t *k)
{
    if (k == NULL) {
        return 0;
    }
    return k->free_frames;
}

/* ---- tasks ---------------------------------------------------------- */

mk_task_id_t mk_task_create(mk_kernel_t *k, const char *name,
                            mk_task_fn fn, void *arg, int priority)
{
    int i;

    if (k == NULL || fn == NULL) {
        return MK_EINVAL;
    }
    for (i = 0; i < MK_MAX_TASKS; i++) {
        mk_task_t *t = &k->tasks[i];
        size_t n;
        if (t->in_use && t->state != MK_TASK_EXITED) {
            continue;
        }
        /* A fresh slot, or recycling an exited task's slot.  A crashed
         * task keeps its slot so it can be restarted. */
        mk_zero(t, sizeof(*t));
        t->in_use = 1;
        if (name != NULL) {
            for (n = 0; n < MK_TASK_NAME_MAX - 1 && name[n] != '\0'; n++) {
                t->name[n] = name[n];
            }
            t->name[n] = '\0';
        }
        t->fn = fn;
        t->arg = arg;
        t->priority = priority;
        t->state = MK_TASK_READY;
        t->last_result = MK_OK;
        t->blocked_endpoint = -1;
        t->deadline = UINT64_MAX;
        return i;
    }
    return MK_ENOSPC;
}

static int task_stop(mk_kernel_t *k, mk_task_id_t id,
                     enum mk_task_state state)
{
    mk_task_t *t;
    if (!task_valid(k, id)) {
        return MK_EINVAL;
    }
    t = &k->tasks[id];
    if (t->state == MK_TASK_EXITED && state == MK_TASK_EXITED) {
        return MK_OK;
    }
    t->state = state;
    t->blocked_endpoint = -1;
    t->deadline = UINT64_MAX;
    t->has_pending_send = 0;
    t->pending_len = 0;
    return MK_OK;
}

int mk_task_exit(mk_kernel_t *k, mk_task_id_t id)
{
    return task_stop(k, id, MK_TASK_EXITED);
}

int mk_task_crash(mk_kernel_t *k, mk_task_id_t id)
{
    if (!task_valid(k, id) || k->tasks[id].state == MK_TASK_EXITED) {
        return MK_EINVAL;
    }
    return task_stop(k, id, MK_TASK_CRASHED);
}

int mk_task_restart(mk_kernel_t *k, mk_task_id_t id)
{
    mk_task_t *t;
    if (!task_valid(k, id)) {
        return MK_EINVAL;
    }
    t = &k->tasks[id];
    if (t->state != MK_TASK_EXITED && t->state != MK_TASK_CRASHED) {
        return MK_EINVAL;
    }
    t->state = MK_TASK_READY;
    t->blocked_endpoint = -1;
    t->deadline = UINT64_MAX;
    t->has_pending_send = 0;
    t->pending_len = 0;
    t->last_result = MK_OK;
    return MK_OK;
}

const char *mk_task_name(const mk_kernel_t *k, mk_task_id_t id)
{
    if (!task_valid(k, id)) {
        return NULL;
    }
    return k->tasks[id].name;
}

int mk_task_state(const mk_kernel_t *k, mk_task_id_t id)
{
    if (!task_valid(k, id)) {
        return -1;
    }
    return (int)k->tasks[id].state;
}

int mk_task_run_count(const mk_kernel_t *k, mk_task_id_t id)
{
    if (!task_valid(k, id)) {
        return -1;
    }
    return k->tasks[id].run_count;
}

int mk_task_last_result(const mk_kernel_t *k, mk_task_id_t id)
{
    if (!task_valid(k, id)) {
        return MK_EINVAL;
    }
    return k->tasks[id].last_result;
}

/* ---- endpoints and capabilities ------------------------------------- */

int mk_endpoint_create(mk_kernel_t *k, mk_task_id_t owner)
{
    int i;
    if (!task_live(k, owner)) {
        return MK_EINVAL;
    }
    for (i = 0; i < MK_MAX_ENDPOINTS; i++) {
        if (!k->endpoints[i].in_use) {
            mk_zero(&k->endpoints[i], sizeof(k->endpoints[i]));
            k->endpoints[i].in_use = 1;
            k->endpoints[i].owner = owner;
            return i;
        }
    }
    return MK_ENOSPC;
}

/* Handle layout: bits 0..7 slot+1, bits 8..30 generation. */
static mk_cap_t cap_encode(int slot, uint32_t generation)
{
    return (mk_cap_t)(((generation & 0x7fffffu) << 8) |
                      (uint32_t)(slot + 1));
}

mk_cap_t mk_cap_grant(mk_kernel_t *k, int endpoint,
                      mk_task_id_t holder, int rights)
{
    int i;
    if (k == NULL || endpoint < 0 || endpoint >= MK_MAX_ENDPOINTS ||
        !k->endpoints[endpoint].in_use || !task_live(k, holder) ||
        rights == 0 || (rights & ~(MK_RIGHT_SEND | MK_RIGHT_RECV)) != 0) {
        return MK_EINVAL;
    }
    for (i = 0; i < MK_MAX_CAPS; i++) {
        mk_cap_slot_t *slot = &k->caps[i];
        if (!slot->in_use) {
            slot->in_use = 1;
            slot->endpoint = endpoint;
            slot->holder = holder;
            slot->rights = rights;
            slot->generation++;
            if ((slot->generation & 0x7fffffu) == 0) {
                slot->generation++; /* keep the encoded value nonzero */
            }
            return cap_encode(i, slot->generation);
        }
    }
    return MK_ENOSPC;
}

/*
 * Validate a handle for a specific holder and right.  Returns the
 * endpoint id, or a negative error.  Every failure mode (out of range,
 * stale generation, revoked, wrong holder, wrong rights) is rejected
 * without touching kernel state.
 */
static int cap_validate(mk_kernel_t *k, mk_cap_t cap,
                        mk_task_id_t holder, int right)
{
    int slot_index;
    uint32_t generation;
    const mk_cap_slot_t *slot;

    if (k == NULL || cap <= 0) {
        return MK_EBADHANDLE;
    }
    slot_index = (cap & 0xff) - 1;
    generation = ((uint32_t)cap >> 8) & 0x7fffffu;
    if (slot_index < 0 || slot_index >= MK_MAX_CAPS || generation == 0) {
        return MK_EBADHANDLE;
    }
    slot = &k->caps[slot_index];
    if (!slot->in_use ||
        (slot->generation & 0x7fffffu) != generation) {
        return MK_EBADHANDLE; /* revoked or stale copy */
    }
    if (slot->holder != holder) {
        return MK_EPERM;
    }
    if ((slot->rights & right) == 0) {
        return MK_EPERM;
    }
    if (!k->endpoints[slot->endpoint].in_use) {
        return MK_EBADHANDLE;
    }
    return slot->endpoint;
}

int mk_cap_revoke(mk_kernel_t *k, mk_cap_t cap)
{
    int slot_index;
    uint32_t generation;
    mk_cap_slot_t *slot;

    if (k == NULL || cap <= 0) {
        return MK_EBADHANDLE;
    }
    slot_index = (cap & 0xff) - 1;
    generation = ((uint32_t)cap >> 8) & 0x7fffffu;
    if (slot_index < 0 || slot_index >= MK_MAX_CAPS || generation == 0) {
        return MK_EBADHANDLE;
    }
    slot = &k->caps[slot_index];
    if (!slot->in_use ||
        (slot->generation & 0x7fffffu) != generation) {
        return MK_EBADHANDLE;
    }
    slot->in_use = 0;
    slot->generation++; /* invalidate every copy of the handle */
    return MK_OK;
}

/* ---- IPC ------------------------------------------------------------ */

static void wake_one_receiver(mk_kernel_t *k, int endpoint)
{
    int i;
    for (i = 0; i < MK_MAX_TASKS; i++) {
        mk_task_t *t = &k->tasks[i];
        if (t->in_use && t->state == MK_TASK_BLOCKED_RECV &&
            t->blocked_endpoint == endpoint) {
            t->state = MK_TASK_READY;
            t->blocked_endpoint = -1;
            t->deadline = UINT64_MAX;
            t->last_result = MK_OK;
            return;
        }
    }
}

static void enqueue(mk_kernel_t *k, int endpoint, mk_task_id_t sender,
                    const void *data, size_t len)
{
    mk_endpoint_t *ep = &k->endpoints[endpoint];
    mk_message_t *msg = &ep->queue[ep->tail];
    msg->sender = sender;
    msg->len = len;
    if (len > 0) {
        mk_copy(msg->data, data, len);
    }
    ep->tail = (ep->tail + 1) % MK_QUEUE_DEPTH;
    ep->count++;
    k->messages++;
    wake_one_receiver(k, endpoint);
}

/*
 * Move blocked senders' pending messages into queues that now have
 * room, waking each sender.  Called after a receive frees a slot and
 * at the top of mk_schedule(), so a pending send always completes at
 * the first opportunity and tests can observe the wakeup.
 */
static void complete_pending_sends(mk_kernel_t *k)
{
    int i;
    int progress = 1;
    while (progress) {
        progress = 0;
        for (i = 0; i < MK_MAX_TASKS; i++) {
            mk_task_t *t = &k->tasks[i];
            int endpoint;
            if (!t->in_use || t->state != MK_TASK_BLOCKED_SEND ||
                !t->has_pending_send) {
                continue;
            }
            endpoint = t->blocked_endpoint;
            if (endpoint < 0 || endpoint >= MK_MAX_ENDPOINTS ||
                !k->endpoints[endpoint].in_use) {
                t->state = MK_TASK_READY;
                t->has_pending_send = 0;
                t->blocked_endpoint = -1;
                t->last_result = MK_EBADHANDLE;
                progress = 1;
                continue;
            }
            if (k->endpoints[endpoint].count < MK_QUEUE_DEPTH) {
                /* Copy out first: enqueue() may wake tasks, and the
                 * pending buffer must survive until it is queued. */
                uint8_t data[MK_MSG_MAX];
                size_t len = t->pending_len;
                mk_copy(data, t->pending_data, len);
                t->state = MK_TASK_READY;
                t->has_pending_send = 0;
                t->pending_len = 0;
                t->blocked_endpoint = -1;
                t->last_result = MK_OK;
                enqueue(k, endpoint, i, data, len);
                progress = 1;
            }
        }
    }
}

int mk_send(mk_kernel_t *k, mk_task_id_t from, mk_cap_t cap,
            const void *data, size_t len)
{
    int endpoint;
    mk_task_t *sender;

    if (!task_live(k, from)) {
        return MK_EINVAL;
    }
    if (len > MK_MSG_MAX) {
        return MK_EMSGSIZE;
    }
    if (len > 0 && data == NULL) {
        return MK_EINVAL;
    }
    endpoint = cap_validate(k, cap, from, MK_RIGHT_SEND);
    if (endpoint < 0) {
        return endpoint;
    }
    sender = &k->tasks[from];
    if (sender->has_pending_send) {
        return MK_EWOULDBLOCK; /* one outstanding blocked send at a time */
    }
    if (k->endpoints[endpoint].count < MK_QUEUE_DEPTH) {
        enqueue(k, endpoint, from, data, len);
        sender->last_result = MK_OK;
        return MK_OK;
    }
    /* Queue full: park the message with the sender and block it. */
    if (len > 0) {
        mk_copy(sender->pending_data, data, len);
    }
    sender->pending_len = len;
    sender->pending_cap = cap;
    sender->has_pending_send = 1;
    sender->blocked_endpoint = endpoint;
    sender->deadline = UINT64_MAX;
    sender->state = MK_TASK_BLOCKED_SEND;
    sender->last_result = MK_EWOULDBLOCK;
    return MK_EWOULDBLOCK;
}

static int recv_common(mk_kernel_t *k, mk_task_id_t to, mk_cap_t cap,
                       void *buf, size_t cap_len, size_t *out_len,
                       mk_task_id_t *out_sender, int use_timeout,
                       uint64_t timeout_ticks)
{
    int endpoint;
    mk_task_t *receiver;
    mk_endpoint_t *ep;

    if (!task_live(k, to)) {
        return MK_EINVAL;
    }
    if (cap_len > 0 && buf == NULL) {
        return MK_EINVAL;
    }
    endpoint = cap_validate(k, cap, to, MK_RIGHT_RECV);
    if (endpoint < 0) {
        return endpoint;
    }
    receiver = &k->tasks[to];
    ep = &k->endpoints[endpoint];

    if (ep->count > 0) {
        mk_message_t *msg = &ep->queue[ep->head];
        if (msg->len > cap_len) {
            receiver->last_result = MK_EMSGSIZE;
            return MK_EMSGSIZE; /* message stays queued */
        }
        if (msg->len > 0) {
            mk_copy(buf, msg->data, msg->len);
        }
        if (out_len != NULL) {
            *out_len = msg->len;
        }
        if (out_sender != NULL) {
            *out_sender = msg->sender;
        }
        ep->head = (ep->head + 1) % MK_QUEUE_DEPTH;
        ep->count--;
        if (receiver->state == MK_TASK_BLOCKED_RECV) {
            receiver->state = MK_TASK_READY;
            receiver->blocked_endpoint = -1;
            receiver->deadline = UINT64_MAX;
        }
        receiver->last_result = MK_OK;
        /* A slot just freed: let a blocked sender complete now. */
        complete_pending_sends(k);
        return MK_OK;
    }

    if (use_timeout && timeout_ticks == 0) {
        receiver->last_result = MK_ETIMEOUT;
        return MK_ETIMEOUT;
    }
    receiver->blocked_endpoint = endpoint;
    receiver->deadline = use_timeout ? k->ticks + timeout_ticks
                                     : UINT64_MAX;
    if (use_timeout && receiver->deadline < k->ticks) {
        receiver->deadline = UINT64_MAX - 1; /* saturate on overflow */
    }
    receiver->state = MK_TASK_BLOCKED_RECV;
    receiver->last_result = MK_EWOULDBLOCK;
    return MK_EWOULDBLOCK;
}

int mk_recv(mk_kernel_t *k, mk_task_id_t to, mk_cap_t cap,
            void *buf, size_t cap_len, size_t *out_len,
            mk_task_id_t *out_sender)
{
    return recv_common(k, to, cap, buf, cap_len, out_len, out_sender,
                       0, 0);
}

int mk_recv_timeout(mk_kernel_t *k, mk_task_id_t to, mk_cap_t cap,
                    void *buf, size_t cap_len, size_t *out_len,
                    mk_task_id_t *out_sender, uint64_t timeout_ticks)
{
    return recv_common(k, to, cap, buf, cap_len, out_len, out_sender,
                       1, timeout_ticks);
}

/* ---- scheduler and time --------------------------------------------- */

void mk_tick(mk_kernel_t *k)
{
    int i;
    if (k == NULL) {
        return;
    }
    k->ticks++;
    for (i = 0; i < MK_MAX_TASKS; i++) {
        mk_task_t *t = &k->tasks[i];
        if (t->in_use && t->state == MK_TASK_BLOCKED_RECV &&
            t->deadline != UINT64_MAX && k->ticks >= t->deadline) {
            t->state = MK_TASK_READY;
            t->blocked_endpoint = -1;
            t->deadline = UINT64_MAX;
            t->last_result = MK_ETIMEOUT;
        }
    }
}

uint64_t mk_ticks(const mk_kernel_t *k)
{
    if (k == NULL) {
        return 0;
    }
    return k->ticks;
}

int mk_schedule(mk_kernel_t *k)
{
    int i;
    int best_priority = 0;
    int have_ready = 0;
    int chosen = -1;
    mk_task_t *t;

    if (k == NULL) {
        return -1;
    }
    complete_pending_sends(k);

    for (i = 0; i < MK_MAX_TASKS; i++) {
        if (k->tasks[i].in_use &&
            k->tasks[i].state == MK_TASK_READY) {
            if (!have_ready || k->tasks[i].priority > best_priority) {
                best_priority = k->tasks[i].priority;
                have_ready = 1;
            }
        }
    }
    if (!have_ready) {
        return -1;
    }
    /* Round-robin within the best priority: scan starting just after
     * the task that ran last, wrapping once. */
    for (i = 1; i <= MK_MAX_TASKS; i++) {
        int idx = (k->rr_cursor + i) % MK_MAX_TASKS;
        if (idx < 0) {
            idx += MK_MAX_TASKS;
        }
        if (k->tasks[idx].in_use &&
            k->tasks[idx].state == MK_TASK_READY &&
            k->tasks[idx].priority == best_priority) {
            chosen = idx;
            break;
        }
    }
    if (chosen < 0) {
        return -1; /* unreachable given have_ready */
    }

    t = &k->tasks[chosen];
    t->state = MK_TASK_RUNNING;
    t->run_count++;
    k->switches++;
    k->rr_cursor = chosen;
    k->current = chosen;
    t->fn(t->arg);
    k->current = -1;
    /* If the step blocked, exited or crashed the task, that state
     * stands; otherwise it goes back to READY for its next quantum. */
    if (t->state == MK_TASK_RUNNING) {
        t->state = MK_TASK_READY;
    }
    return chosen;
}
