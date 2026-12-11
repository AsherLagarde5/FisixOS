/* fisix_heap.c - kernel heap allocator for FisixOS.
 *
 * K&R malloc (Kernighan & Ritchie, "The C Programming
 * Language" 2nd ed., section 8.7): a circular free list of
 * blocks, each headed by a Header giving its size in Header
 * units. malloc splits a block that is bigger than needed;
 * free inserts the block back in address order and coalesces
 * with both neighbours. The only FisixOS-specific part is
 * morecore: instead of sbrk(), it grabs 4 KiB pages from the
 * page provider given to fisix_heap_init() and inserts each
 * page as one free block. Blocks never span pages, so the
 * largest allocation is FISIX_HEAP_MAX_ALLOC (4064 bytes).
 *
 * Failure behaviour: malloc/calloc/realloc return NULL when
 * the heap is uninitialised, the request is over one page, or
 * the page provider is out of pages / the max_pages cap is
 * hit. NULL is never a valid heap pointer.
 *
 * Not thread-safe (see fisix_heap.h). All state is static,
 * like the rest of the kernel.
 */
#include "fisix_heap.h"
#include "fisix_libc.h"

#ifndef FISIX_HOST_TEST
#include "ring3.h"
#endif

/* One header unit is 16 bytes (a pointer + a size, aligned to
 * long double), so every allocation is 16-byte aligned and
 * block sizes stay in whole units. long double is used
 * deliberately instead of max_align_t: GCC's max_align_t is
 * 32 bytes on x86-64, which would waste a whole unit per
 * block and shrink the largest allocation; 16 bytes covers
 * every type the kernel allocates (pointers, doubles, and
 * 16-byte SIMD types). The static assert below pins it. */
typedef union header {
    struct {
        union header *ptr; /* next block in the free list */
        size_t size;       /* this block's size, in Header units */
    } s;
    long double _align;
} Header;

_Static_assert(sizeof(Header) == 16,
               "fisix heap Header must be one 16-byte unit");

#define FISIX_HEAP_UNITS_PER_PAGE (FISIX_HEAP_PAGE_SIZE / sizeof(Header))

static Header g_heap_base; /* empty list to get started */
static Header *g_heap_freep = NULL; /* start of the free list */
static fisix_heap_page_alloc_fn g_page_alloc = NULL;
static fisix_heap_page_free_fn g_page_free = NULL;
static uint32_t g_heap_max_pages = 0;
static uint32_t g_heap_pages = 0; /* pages grabbed so far */
static size_t g_heap_bytes_used = 0; /* allocated blocks, headers incl. */
static int g_heap_ready = 0;

/* Pages grabbed, for fisix_heap_check() and the wild-free
 * sanity check in fisix_free(). Capped at
 * FISIX_HEAP_MAX_PAGES entries, which is also the default
 * max_pages, so in the normal configuration every grabbed
 * page is tracked. If a heap is initialised with a larger
 * cap, pages past the cap are untracked and the checks that
 * need the list are skipped for them (documented in the
 * check functions). */
static void *g_heap_page_list[FISIX_HEAP_MAX_PAGES];
static uint32_t g_heap_pages_tracked = 0;

static int heap_page_tracked(const void *p)
{
    uint32_t i;
    uintptr_t a = (uintptr_t)p;
    for (i = 0; i < g_heap_pages_tracked; i++) {
        uintptr_t base = (uintptr_t)g_heap_page_list[i];
        if (a >= base && a < base + FISIX_HEAP_PAGE_SIZE) return 1;
    }
    return 0;
}

/* Insert block bp into the free list in address order,
 * coalescing with neighbours. bp is NOT accounted in
 * g_heap_bytes_used: callers adjust that themselves (malloc
 * adds, fisix_free subtracts, morecore adds nothing because
 * the page was never allocated). */
static void heap_insert_free(Header *bp)
{
    Header *p;
    for (p = g_heap_freep; !(bp > p && bp < p->s.ptr); p = p->s.ptr) {
        /* p is the last block before the wrap-around (its next
         * pointer is <= p, i.e. the list wraps here), and bp is
         * either past p or before p->s.ptr: exactly the slot
         * for a block that belongs at the top or the bottom. */
        if (p >= p->s.ptr && (bp > p || bp < p->s.ptr)) break;
    }
    /* Coalesce with the upper neighbour first (bp + size == next). */
    if (bp + bp->s.size == p->s.ptr) {
        bp->s.size += p->s.ptr->s.size;
        bp->s.ptr = p->s.ptr->s.ptr;
    } else {
        bp->s.ptr = p->s.ptr;
    }
    /* Coalesce with the lower neighbour (p + size == bp). */
    if (p + p->s.size == bp) {
        p->s.size += bp->s.size;
        p->s.ptr = bp->s.ptr;
    } else {
        p->s.ptr = bp;
    }
    g_heap_freep = p;
}

/* Grab one page from the provider and add it to the free
 * list. Returns 0, or -1 when the cap is hit or the provider
 * is out of pages. */
static int heap_morecore(void)
{
    void *page;
    Header *hp;
    if (g_heap_pages >= g_heap_max_pages) return -1;
    if (!g_page_alloc) return -1;
    page = g_page_alloc();
    if (!page) return -1;
    if (g_heap_pages_tracked < FISIX_HEAP_MAX_PAGES) {
        g_heap_page_list[g_heap_pages_tracked++] = page;
    }
    g_heap_pages++;
    hp = (Header *)page;
    hp->s.size = FISIX_HEAP_UNITS_PER_PAGE;
    /* The free list stores whole pages; the header unit is
     * part of the block, exactly as K&R's morecore does. */
    heap_insert_free(hp);
    return 0;
}

int fisix_heap_init(fisix_heap_page_alloc_fn alloc,
                    fisix_heap_page_free_fn free_fn,
                    uint32_t max_pages)
{
    if (g_heap_ready) return -1; /* no re-init of a live heap */
    if (!alloc || !free_fn) return -1;
    g_page_alloc = alloc;
    g_page_free = free_fn;
    g_heap_max_pages = max_pages ? max_pages : FISIX_HEAP_MAX_PAGES;
    g_heap_pages = 0;
    g_heap_pages_tracked = 0;
    g_heap_bytes_used = 0;
    g_heap_base.s.ptr = &g_heap_base;
    g_heap_base.s.size = 0;
    g_heap_freep = &g_heap_base;
    /* Start with one page so the first malloc never has to
     * grow the heap in the middle of a call chain. */
    if (heap_morecore() != 0) {
        g_page_alloc = NULL;
        g_page_free = NULL;
        return -1;
    }
    g_heap_ready = 1;
    return 0;
}

int fisix_heap_ready(void)
{
    return g_heap_ready;
}

void *fisix_malloc(size_t nbytes)
{
    Header *p, *prevp;
    size_t nunits;
    if (!g_heap_ready) return NULL;
    /* Reject oversize requests BEFORE the unit math below:
     * (nbytes + 15) / 16 + 1 wraps for nbytes near SIZE_MAX,
     * which used to turn fisix_malloc(SIZE_MAX) into a tiny
     * 2-unit block -- and fisix_calloc(1, SIZE_MAX) into a
     * SIZE_MAX-byte memset into that block. */
    if (nbytes > FISIX_HEAP_MAX_ALLOC) return NULL;
    /* One header unit for the header itself, rounded up.
     * Minimum block is 2 units (header + at least 1 unit of
     * payload), so malloc(0) returns a usable tiny block
     * instead of NULL; callers must not treat it as "no
     * memory". */
    nunits = (nbytes + sizeof(Header) - 1) / sizeof(Header) + 1;
    if (nunits < 2) nunits = 2;
    if (nunits > FISIX_HEAP_UNITS_PER_PAGE) return NULL;
    prevp = g_heap_freep;
    if (!prevp) return NULL; /* init grabbed a page; unreachable */
    for (p = prevp->s.ptr; ; prevp = p, p = p->s.ptr) {
        if (p->s.size >= nunits) {
            if (p->s.size == nunits) {
                prevp->s.ptr = p->s.ptr;
            } else {
                /* Split: take nunits off the END of the free
                 * block so its start (and its free-list link)
                 * stays put. */
                p->s.size -= nunits;
                p += p->s.size;
                p->s.size = nunits;
            }
            g_heap_freep = prevp;
            g_heap_bytes_used += nunits * sizeof(Header);
            return (void *)(p + 1);
        }
        if (p == g_heap_freep) {
            /* Went right round the list without finding room. */
            if (heap_morecore() != 0) return NULL;
        }
    }
}

/* Cheap sanity net, so a wild pointer does not corrupt the
 * list. A real heap pointer is 16-byte aligned, lies in a
 * tracked page, and heads a block of at least 2 units and
 * at most one page. (When pages past the tracking cap
 * exist, the address check is skipped: it cannot be
 * trusted then, and the size check still applies.) This
 * does NOT make double-free safe: freeing the same block
 * twice passes every check and corrupts the list. */
static int heap_ptr_sane(void *ap)
{
    Header *bp = (Header *)ap - 1;
    if ((uintptr_t)ap % sizeof(Header) != 0) return 0;
    if (g_heap_pages <= FISIX_HEAP_MAX_PAGES &&
        !heap_page_tracked(bp))
        return 0;
    if (bp->s.size < 2 || bp->s.size > FISIX_HEAP_UNITS_PER_PAGE)
        return 0;
    return 1;
}

void fisix_free(void *ap)
{
    Header *bp;
    if (!ap || !g_heap_ready) return;
    /* A free that fails the sanity check is silently ignored. */
    if (!heap_ptr_sane(ap)) return;
    bp = (Header *)ap - 1;
    g_heap_bytes_used -= bp->s.size * sizeof(Header);
    heap_insert_free(bp);
}

void *fisix_calloc(size_t n, size_t sz)
{
    void *p;
    size_t total;
    if (sz != 0 && n > ((size_t)-1) / sz) return NULL; /* overflow */
    total = n * sz;
    p = fisix_malloc(total);
    if (p) fisix_memset(p, 0, total);
    return p;
}

void *fisix_realloc(void *ap, size_t nbytes)
{
    Header *bp;
    void *np;
    size_t old_bytes, copy;
    if (!ap) return fisix_malloc(nbytes);
    if (nbytes == 0) {
        fisix_free(ap);
        return NULL;
    }
    if (!g_heap_ready) return NULL;
    /* Same sanity net as fisix_free: realloc used to read the
     * header of any pointer it was handed, so a wild pointer
     * meant trusting garbage as a block size (and copying
     * that many bytes). A pointer that fails the check is
     * left untouched and NULL is returned. */
    if (!heap_ptr_sane(ap)) return NULL;
    bp = (Header *)ap - 1;
    /* If the block is already big enough, keep it: realloc
     * never shrinks in place here (splitting the tail would
     * need the free list to know the block is allocated, which
     * it does not track). */
    old_bytes = (bp->s.size - 1) * sizeof(Header);
    if (old_bytes >= nbytes) return ap;
    np = fisix_malloc(nbytes);
    if (!np) return NULL;
    copy = old_bytes < nbytes ? old_bytes : nbytes;
    fisix_memcpy(np, ap, copy);
    fisix_free(ap);
    return np;
}

char *fisix_strdup(const char *s)
{
    size_t n;
    char *d;
    if (!s) return NULL;
    n = fisix_strlen(s) + 1;
    d = (char *)fisix_malloc(n);
    if (d) fisix_memcpy(d, s, n);
    return d;
}

size_t fisix_heap_bytes_total(void)
{
    return (size_t)g_heap_pages * FISIX_HEAP_PAGE_SIZE;
}

size_t fisix_heap_bytes_used(void)
{
    return g_heap_bytes_used;
}

size_t fisix_heap_bytes_free(void)
{
    Header *p;
    size_t free_bytes = 0;
    size_t steps = 0;
    size_t limit;
    if (!g_heap_ready || !g_heap_freep) return 0;
    /* Walk the circular list once, with a step bound so a
     * corrupted list cannot spin forever. */
    limit = (size_t)g_heap_pages * FISIX_HEAP_UNITS_PER_PAGE + 2;
    p = g_heap_freep;
    do {
        free_bytes += p->s.size * sizeof(Header);
        p = p->s.ptr;
        if (++steps > limit) return 0; /* corrupt list */
    } while (p != g_heap_freep);
    /* The base pseudo-block has size 0 and adds nothing. */
    return free_bytes;
}

uint32_t fisix_heap_pages_grabbed(void)
{
    return g_heap_pages;
}

uint32_t fisix_heap_max_pages(void)
{
    return g_heap_max_pages;
}

/* Return codes: 0 = intact; -1 = not initialised; -2 = free
 * list does not close (or a block pointer is wild); -3 = a
 * block size is impossible; -4 = a free block lies outside
 * the tracked pages; -5 = used + free does not add up to
 * the pages grabbed. */
int fisix_heap_check(void)
{
    Header *p;
    size_t free_bytes = 0;
    size_t steps = 0;
    size_t limit;
    if (!g_heap_ready || !g_heap_freep) return -1;
    limit = (size_t)g_heap_pages * FISIX_HEAP_UNITS_PER_PAGE + 2;
    p = g_heap_freep;
    do {
        if (!p) return -2;
        if (p->s.size > FISIX_HEAP_UNITS_PER_PAGE) return -3;
        /* Free blocks are whole pages or splits of them, so
         * size 0 only belongs to the base pseudo-block. */
        if (p != &g_heap_base && p->s.size < 1) return -3;
        if (p != &g_heap_base &&
            g_heap_pages <= FISIX_HEAP_MAX_PAGES &&
            !heap_page_tracked(p))
            return -4;
        free_bytes += p->s.size * sizeof(Header);
        p = p->s.ptr;
        if (++steps > limit) return -2;
    } while (p != g_heap_freep);
    if (g_heap_bytes_used + free_bytes != fisix_heap_bytes_total())
        return -5;
    return 0;
}

#ifndef FISIX_HOST_TEST
/* ---------- kernel backend: the ring-3 frame allocator ---------- */

static void *heap_kernel_alloc_page(void)
{
    uint64_t f = ring3_alloc_frame();
    void *p;
    if (!f) return NULL;
    p = ring3_phys_to_ptr(f);
    fisix_memset(p, 0, FISIX_HEAP_PAGE_SIZE);
    return p;
}

static void heap_kernel_free_page(void *page)
{
    if (!page) return;
    ring3_free_frame((uint64_t)(uintptr_t)page);
}

int fisix_heap_init_kernel(void)
{
    if (!ring3_ready()) return -1;
    return fisix_heap_init(heap_kernel_alloc_page,
                           heap_kernel_free_page,
                           FISIX_HEAP_MAX_PAGES);
}

#else /* FISIX_HOST_TEST */

int fisix_heap_init_kernel(void)
{
    return -1; /* host tests supply their own page provider */
}

#endif
