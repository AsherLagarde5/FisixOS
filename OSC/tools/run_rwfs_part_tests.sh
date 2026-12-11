#!/bin/bash
# Run the read/write filesystem + partitioning host tests, then the
# independent Python verifiers. Run from OSC/ (the script cds there).
# Logs land in tools/rwfs_host_test.log, tools/part_host_test.log,
# tools/verify_multiboot_disk.log and tools/verify_rwfs_img.log.
# Exit code is non-zero if any step fails.
set -u
cd "$(dirname "$0")/.." || exit 1
OSC=$(pwd)
fail=0

echo "=== build rwfs_host_test ==="
gcc -O1 -g -Wall -Wextra -Ikernel/drivers -Iboot -Ikernel \
    tools/rwfs_host_test.c kernel/drivers/fat.c \
    kernel/drivers/vfs.c kernel/drivers/deb.c \
    kernel/drivers/deb_inflate.c kernel/drivers/deb_xz.c \
    kernel/drivers/deb_zstd.c kernel/drivers/deb_embedded.c \
    kernel/drivers/xz/xz_crc32.c kernel/drivers/xz/xz_crc64.c \
    kernel/drivers/xz/xz_dec_stream.c kernel/drivers/xz/xz_dec_lzma2.c \
    kernel/drivers/xz/xz_dec_bcj.c kernel/drivers/zstd/zstddeclib.c \
    -o /tmp/rwfs_host_test 2>&1 | tee tools/rwfs_host_test.log
if [ "${PIPESTATUS[0]}" -ne 0 ]; then echo "BUILD FAILED: rwfs_host_test"; exit 1; fi

echo "=== run rwfs_host_test ==="
/tmp/rwfs_host_test tools/rwfs_test.img tools/test-fisixapp.deb 2>&1 | tee -a tools/rwfs_host_test.log
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1

echo "=== build part_host_test ==="
gcc -O1 -g -Wall -Wextra -Ikernel/drivers \
    tools/part_host_test.c kernel/drivers/part.c \
    kernel/drivers/fat.c kernel/drivers/block.c \
    kernel/drivers/bootcfg.c -o /tmp/part_host_test 2>&1 | tee tools/part_host_test.log
if [ "${PIPESTATUS[0]}" -ne 0 ]; then echo "BUILD FAILED: part_host_test"; exit 1; fi

echo "=== run part_host_test ==="
/tmp/part_host_test tools/multiboot_test.img tools/mbr_test.img 2>&1 | tee -a tools/part_host_test.log
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1

echo "=== independent verify: multiboot disk ==="
python3 tools/verify_multiboot_disk.py tools/multiboot_test.img tools/mbr_test.img 2>&1 | tee tools/verify_multiboot_disk.log
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1

echo "=== independent verify: rwfs image ==="
python3 tools/verify_rwfs_img.py tools/rwfs_test.img 2>&1 | tee tools/verify_rwfs_img.log
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1

if [ "$fail" -eq 0 ]; then echo "ALL RWFS+PART TESTS PASSED"; else echo "SOME TESTS FAILED (see logs above)"; fi
exit $fail
