/* fisix_heap.h - kernel heap allocator for FisixOS.
 *
 * A small K&R-style free-list allocator (the classic Kernighan
 * & Ritchie malloc: circular free list, split blocks, coalesce
 * on free) over 4 KiB pages supplied by a page provider. On the
 * kernel the provider is the ring-3 frame allocator
 * (ring3_alloc_frame / ring3_free_frame); see
 * fisix_heap_init_kernel(). On host tests the provider is
 * whatever the test supplies (plain malloc'ed pages).
 *
 * This is the kernel's first heap. It replaces the "all state
 * is static" rule: drivers that used to keep fixed-size static
 * buffers can now allocate. It is deliberately small and
 * explicit about its limits:
 *
 *   - Single-threaded. The kernel has no locks yet; callers
 *     must not allocate from interrupt context while another
 *     context is mid-allocation. (In practice: boot and the
 *     shell are single-threaded, so this is fine today.)
 *   - Pages are grabbed on demand, one at a time, up to
 *     max_pages (default FISIX_HEAP_MAX_PAGES, 4 MiB). A
 *     malloc that needs a new page when the cap is hit, or
 *     when the frame allocator is empty, returns NULL.
 *   - Blocks never span pages: a request larger than one page
 *     minus a header (4064 bytes) returns NULL. Large buffers
 *     still need the frame allocator directly. (A multi-page
 *     block allocator is a future step, not this one.)
 *   - free(NULL) is a no-op. realloc(NULL, n) is malloc(n).
 *     realloc(p, 0) frees p and returns NULL. calloc checks
 *     for n*size overflow and returns NULL on overflow.
 *   - Double-free and freeing a wild pointer are undefined
 *     behaviour, as in C. fisix_free and fisix_realloc do a
 *     cheap sanity check (pointer inside a tracked page,
 *     plausible header): a free that fails it is silently
 *     ignored and a realloc that fails it returns NULL
 *     without touching the pointer, so one wild pointer does
 *     not corrupt the list; it does NOT make double-free
 *     safe. Oversize requests (including sizes near SIZE_MAX,
 *     whose unit math would wrap) return NULL. fisix_heap_check()
 *     walks the free list and reports corruption for tests.
 *   - No shutdown: the heap lives for the life of the boot.
 *     fisix_heap_init() refuses a second init.
 *
 * API: malloc / free / calloc / realloc / strdup, all
 * fisix_-prefixed so they never collide with a hosted libc
 * in host-test builds. The plain names are NOT provided:
 * kernel code says fisix_malloc, and that is intentional.
 */
#ifndef FISIX_HEAP_H
#define FISIX_HEAP_H

#include <stddef.h>
#include <stdint.h>

#define FISIX_HEAP_PAGE_SIZE 4096u
/* Default cap: 1024 pages = 4 MiB of heap. The ring-3 heap
 * limit in ring3.h is 8 MiB for user processes; the kernel
 * heap is separate and smaller on purpose. */
#define FISIX_HEAP_MAX_PAGES 1024u
/* Largest single allocation: one page minus one header. */
#define FISIX_HEAP_MAX_ALLOC (FISIX_HEAP_PAGE_SIZE - 16u)

/* Page provider: alloc returns a 4 KiB page (contents
 * unspecified; the heap zeroes what it needs) or NULL when
 * out of pages; free returns a page to the provider. */
typedef void *(*fisix_heap_page_alloc_fn)(void);
typedef void (*fisix_heap_page_free_fn)(void *page);

/* Initialise the heap from a page provider. max_pages caps
 * the pages grabbed (0 = use FISIX_HEAP_MAX_PAGES). Returns 0
 * on success, -1 if already initialised, the provider is
 * NULL, or no page could be grabbed for the first block.
 * The heap starts by grabbing ONE page; more are grabbed on
 * demand. */
int fisix_heap_init(fisix_heap_page_alloc_fn alloc,
                    fisix_heap_page_free_fn free_fn,
                    uint32_t max_pages);
/* Kernel backend: the ring-3 frame allocator. Requires
 * ring3_init() to have succeeded (returns -1 otherwise).
 * Host-test builds: always returns -1; the test supplies its
 * own provider to fisix_heap_init(). */
int fisix_heap_init_kernel(void);
int fisix_heap_ready(void);

void *fisix_malloc(size_t n);
void fisix_free(void *p);
void *fisix_calloc(size_t n, size_t sz);
void *fisix_realloc(void *p, size_t n);
char *fisix_strdup(const char *s);

/* Stats, for the boot log and tests. bytes_total is the pages
 * grabbed so far; bytes_used counts allocated blocks
 * including their headers; bytes_free is the free list. */
size_t fisix_heap_bytes_total(void);
size_t fisix_heap_bytes_used(void);
size_t fisix_heap_bytes_free(void);
uint32_t fisix_heap_pages_grabbed(void);
uint32_t fisix_heap_max_pages(void);
/* Integrity walk: 0 = the free list is consistent (all blocks
 * sane, sizes add up to the pages grabbed). Non-zero = the
 * heap is corrupt; see the return codes in fisix_heap.c. */
int fisix_heap_check(void);

#endif
