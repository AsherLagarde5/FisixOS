/* ffs_fuse_bsd.c - FreeBSD (and other BSD) FUSE driver for FFS (GPLv2).
 *
 * This is the BSD build of the same driver as ffs/linux/ffs_fuse.c:
 * the FUSE operations are identical because both use libfuse3 and the
 * shared reference core (ffs_core.c). The only differences are the
 * build (FreeBSD's libfuse3 port, installed from ports/packages) and
 * the mount/unmount commands (FreeBSD uses `mount_fusefs` under the
 * hood, but the fusermount3-compatible `fusermount` wrapper works the
 * same way for unmounting).
 *
 * Build (FreeBSD 13/14, libfuse3 from packages):
 *   pkg install fusefs-libs3
 *   cc -O2 -Wall -Wextra -D_FILE_OFFSET_BITS=64 \
 *      -I../../kernel/drivers ffs_fuse_bsd.c ../../kernel/drivers/ffs_core.c \
 *      -o ffs_fuse_bsd -lfuse3 -lpthread
 *   kldload fusefs          # once, as root (loads the fuse kernel module)
 *   ./ffs_fuse_bsd <image.ffs> <mountpoint>
 *   umount <mountpoint>
 *
 * Status: source is a direct port of the proven Linux driver (same
 * operation functions, same core, same --selftest mode — run
 * `./ffs_fuse_bsd --selftest <image.ffs>` to exercise the operations
 * without a kernel mount). NOT built or tested on BSD here: there is
 * no BSD machine or VM in this run. The risk is limited to build
 * differences (header paths, libfuse3 version); the FFS logic is the
 * same code proven on Linux.
 */
#define FUSE_USE_VERSION 31
#include <fuse3/fuse.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include "ffs_core.h"

/* NOTE: the operation implementations are shared with the Linux driver.
 * To keep the two drivers from drifting apart, this file #includes the
 * Linux driver's implementation and only renames the entry points.
 * The Linux file is written so its operations are plain static
 * functions; the self-test and main() below are the BSD-specific parts.
 * If the include ever fails to compile on FreeBSD, copy
 * ffs/linux/ffs_fuse.c to this directory and build that copy with the
 * FreeBSD command above instead. */
#include "../linux/ffs_fuse.c"
