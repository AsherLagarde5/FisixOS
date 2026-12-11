# FisixOS kernel libc + heap

Minimal freestanding libc and heap allocator for the kernel,
added 2026-12-08 (scheduled task `fisixos-libc-heap`).
Before this, the kernel had no libc and no heap: every driver
rolled its own byte-loop helpers and all state was static.
This is a first step, not a full libc port.

## Files

| File | What it is |
|---|---|
| `kernel/lib/fisix_libc.h` / `.c` | String/memory helpers (`fisix_*`) |
| `kernel/lib/fisix_heap.h` / `.c` | K&R free-list heap (`fisix_malloc` etc.) |
| `kernel/drivers/ring3.c` | Now uses `fisix_*` instead of its private `r3_*` helpers |
| `kernel/kernel.c` | Boots the heap after `ring3_init()` + a self-check |
| `tools/heap_host_test.c` | Host test: 118 checks, 0 failures |
| `tools/heap_host_test.log` | Last run's log |

No Makefile change was needed: `KERNEL_C_SRCS` is a `find`
over `kernel/`, so the new `kernel/lib/` files are picked up
by `make kernel` automatically.

## libc API (`fisix_*`, in `kernel/lib/fisix_libc.h`)

Memory: `fisix_memset`, `fisix_memcpy`, `fisix_memmove`
(overlap-safe either way), `fisix_memcmp`, `fisix_memchr`.
Strings: `fisix_strlen`, `fisix_strnlen`, `fisix_strcpy`,
`fisix_strncpy`, `fisix_strcmp`, `fisix_strncmp`,
`fisix_strcat`, `fisix_strncat`, `fisix_strchr`,
`fisix_strrchr`, `fisix_strstr`, `fisix_strlcpy`,
`fisix_strlcat` (BSD semantics: always NUL-terminates when
cap > 0, return value is the length it tried to create).
Numbers: `fisix_strtol`, `fisix_strtoul` (base 0/2..36,
clamps on overflow — there is no errno), `fisix_atoi`.

Semantics follow the C standard, except `fisix_strlen(NULL)`
returns 0 instead of being undefined. Everything is a plain
byte loop: no allocation, no hidden calls, safe before any
other subsystem is up.

**Plain names:** this file does NOT define `memcpy`,
`memset`, etc. Those already exist in the kernel, defined by
`kernel/drivers/deb.c` (which is also why GCC-emitted calls
resolve). Redefining them here broke the link with duplicate
symbols, so the `fisix_*` names are the API for new code.
Moving deb.c's six shims (`memcpy`, `memset`, `memmove`,
`strlen`, `memcmp`, `strchr`) into `fisix_libc.c` is the
obvious follow-up, but deb.c is Asher's active unpushed work,
so that move waits for his call. Do not add plain-name
definitions to `fisix_libc.c` without removing deb.c's first.

## Heap API (`fisix_*`, in `kernel/lib/fisix_heap.h`)

K&R malloc (Kernighan & Ritchie, 2nd ed. §8.7): circular
free list, split blocks, coalesce on free. Backed by 4 KiB
pages from a provider callback; on the kernel the provider
is the ring-3 frame allocator (`fisix_heap_init_kernel()`,
needs `ring3_init()` first). Host tests supply malloc'ed
pages instead.

- `fisix_heap_init(alloc, free, max_pages)` — grabs one page
  up front; refuses a second init. `max_pages` 0 means the
  default `FISIX_HEAP_MAX_PAGES` (1024 pages = 4 MiB).
- `fisix_malloc(n)` / `fisix_free(p)` / `fisix_calloc(n, sz)`
  / `fisix_realloc(p, n)` / `fisix_strdup(s)` — standard
  rules: `free(NULL)` is a no-op, `realloc(NULL, n)` is
  `malloc(n)`, `realloc(p, 0)` frees and returns NULL,
  `calloc` refuses `n*sz` overflow with NULL.
- `fisix_heap_bytes_total/used/free()`,
  `fisix_heap_pages_grabbed/max_pages()`,
  `fisix_heap_check()` — walks the free list; 0 is intact,
  negative codes name the corruption (see the `.c`).

Limits, stated plainly:

- **Single allocation cap: 4064 bytes** (`FISIX_HEAP_MAX_ALLOC`).
  Blocks never span pages. A bigger request returns NULL.
  Large buffers still need `ring3_alloc_frame()` directly.
- **Single-threaded, no locks.** Do not allocate from
  interrupt context while another context is mid-allocation.
- **Out of pages / cap hit returns NULL.** The heap grabs
  pages on demand and never returns a page to the provider.
- **Double-free and wild free are UB**, as in C. `fisix_free`
  does a cheap sanity check (16-byte aligned, inside a
  tracked page, plausible header size) and silently ignores
  a free that fails it, so one wild free does not corrupt the
  list — but a double-free passes every check and corrupts
  it. `fisix_heap_check()` exists to catch that in tests.
- **No shutdown.** The heap lives for the life of the boot.

Boot wiring (`kernel_startup`, after `ring3_init`): the heap
is initialised only when `ring3_ready()`, then a self-check
allocates 64 bytes and a 4000-byte block (which forces a
second page grab), writes patterns, verifies them, frees
both, and runs `fisix_heap_check()`. It prints
`[FisixOS] heap init OK, <bytes> bytes` and either
`heap self-check OK` or `heap self-check FAILED` on serial.
A failure is reported, not fatal: boot continues on static
state alone.

## What was tested (2026-12-08, this VM)

- Host test, freshly built: `tools/heap_host_test.c`
  (build command is in its header) — **118 checks, 0
  failures**. Covers every libc function incl. memmove
  overlap both ways, strncpy/strlcpy NUL rules, strtol
  bases/overflow/endptr; heap alloc/free/coalescing/page
  growth, calloc zeroing + overflow, realloc grow/shrink/
  NULL/0, strdup, OOM at a 4-page cap with recovery, wild
  frees, and `fisix_heap_check()` throughout. Log:
  `tools/heap_host_test.log`.
- Ring-3 host test after the ring3.c refactor (build command
  in `tools/ring3_host_test.c` / `docs/RING3.md`, now also
  linking `kernel/lib/fisix_libc.c`): **223 checks, 0
  failures**. The test's build needed two updates: link
  `fisix_libc.c`, and stub the GUI-bridge calls deb.c gained
  since 2026-11-10 (`deb_gui_is_bridged`, `deb_gui_show`,
  `lvgl_port_resume` in `tools/ring3_host_stubs.c`).
- Kernel build: `make kernel` passes (targeted rebuild of
  the four touched files + link), a full `make clean &&
  make kernel` from scratch passes too, and `make` (the EFI
  loader, `EFI/BOOT/BOOTX64.EFI`) also passes — the
  `-I/usr/include/efi` paths in the Makefile point at
  directories that do not exist on this VM, but GCC tolerates
  the missing `-I` dirs and the loader uses the local
  `boot/efi.h`. Only pre-existing warnings in xhci.c /
  generic.c / fisixff.c / jpeg.c; none from the new files.
- Disassembly check: `fisix_memcpy` is a byte loop and the
  file contains no self-calls (GCC pattern-matching cannot
  turn the `fisix_*` loops into calls to themselves).

## NOT tested

- **No QEMU run.** `qemu-system-x86_64` is not installed on
  this VM, and there is no OVMF firmware here, so the boot
  self-check lines were never observed on a real boot. The
  QEMU boot crash from before is still open; this work does
  not claim to fix it.
- **No real hardware.** Nothing in this change has run on a
  PC. The kernel backend (`ring3_alloc_frame` as the page
  provider) is exercised only through the host test's
  malloc'ed pages.

## Next steps

1. QEMU boot: watch for `heap init OK` / `heap self-check OK`
   on serial once QEMU + OVMF are available here.
2. Move deb.c's six plain-name shims into `fisix_libc.c`
   (with Asher's OK) so there is one definition of each.
3. Replace the xz decoder's static bump allocator
   (`fisix_xz_alloc` in `deb_xz.c`) with `fisix_malloc` /
   `fisix_free` — it exists because there was no heap.
4. Multi-page blocks, if anything needs > 4064 bytes from
   the heap; and a lock, if allocation ever happens from
   interrupt context.
5. `linux_syscall.c` still has its own `ls_strlen` etc.;
   switching it to `fisix_*` is the same cleanup as ring3.c.
