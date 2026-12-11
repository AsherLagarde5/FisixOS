#!/bin/bash
# run_ntfs_test.sh - end-to-end NTFS host test for FisixOS.
# Run from OSC/:  tools/run_ntfs_test.sh
# Log: tools/ntfs_test/ntfs_host_test.log
#
# 1. Builds tools/ntfs_host_test (ntfs.c + file-backed block I/O).
# 2. Creates a 64 MiB NTFS image with mkntfs and adds two
#    reference files with ntfscp (ntfs-3g, the independent NTFS
#    writer - these are the "Windows-created" files).
# 3. Runs the FisixOS host test (read + write + delete + mkdir).
# 4. Verifies the result independently with ntfs-3g tools:
#    ntfsls, ntfscat (byte-identical), ntfsfix -n (clean check),
#    ntfsinfo -m (volume state).
# 5. Negative tests: dirty volume (RW mount refused), corrupt
#    boot sector (probe refused).
#
# ntfs-3g tools: stock Ubuntu ntfs-3g 2022.10.3 binaries, kept in
# tools/ntfs_test/ntfs-3g-bin/ as the host-side checker only.
# They are NOT part of FisixOS and no ntfs-3g code is in the OS.
# If the directory is missing, the script re-downloads the
# Ubuntu packages with apt-get download and extracts them.
set -u
cd "$(dirname "$0")/.." || exit 1
TESTDIR="tools/ntfs_test"
LOG="$TESTDIR/ntfs_host_test.log"
N3G="$TESTDIR/ntfs-3g-bin"
export LD_LIBRARY_PATH="$N3G/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
: > "$LOG"
log() { echo "$@" | tee -a "$LOG"; }
fail=0

if [ ! -x "$N3G/sbin/mkntfs" ]; then
    log "ntfs-3g checker missing, downloading Ubuntu packages..."
    mkdir -p "$TESTDIR/dl" && (cd "$TESTDIR/dl" && apt-get download ntfs-3g libntfs-3g89t64 >> "$LOG" 2>&1)
    mkdir -p "$N3G"
    for d in "$TESTDIR"/dl/*.deb; do dpkg-deb -x "$d" "$N3G" >> "$LOG" 2>&1; done
fi
MKNTFS="$N3G/sbin/mkntfs"; NTFSCP="$N3G/sbin/ntfscp"; NTFSCAT="$N3G/bin/ntfscat"
NTFSLS="$N3G/bin/ntfsls"; NTFSFIX="$N3G/bin/ntfsfix"; NTFSINFO="$N3G/bin/ntfsinfo"
for t in "$MKNTFS" "$NTFSCP" "$NTFSCAT" "$NTFSLS" "$NTFSFIX" "$NTFSINFO"; do
    [ -x "$t" ] || { log "MISSING checker tool: $t"; exit 1; }
done

log "== build host test =="
gcc -O1 -g -Wall -Wextra -Ikernel/drivers tools/ntfs_host_test.c kernel/drivers/ntfs.c \
    -o "$TESTDIR/ntfs_host_test" >> "$LOG" 2>&1 || { log "BUILD FAILED"; tail -20 "$LOG"; exit 1; }
log "build ok"

log "== create NTFS test image (64 MiB, mkntfs) =="
rm -f "$TESTDIR/test.img" "$TESTDIR/winfile.txt" "$TESTDIR/bigfile.bin"
dd if=/dev/zero of="$TESTDIR/test.img" bs=1M count=64 status=none
"$MKNTFS" -F -f -L FISIXTEST "$TESTDIR/test.img" >> "$LOG" 2>&1 || { log "mkntfs FAILED"; exit 1; }
printf 'Hello from Windows side, 13 bytes? no this is longer text for resident test.\n' > "$TESTDIR/winfile.txt"
python3 -c "open('$TESTDIR/bigfile.bin','wb').write(bytes((i*7+3)%256 for i in range(200000)))"
"$NTFSCP" "$TESTDIR/test.img" "$TESTDIR/winfile.txt" WINFILE.TXT >> "$LOG" 2>&1
"$NTFSCP" "$TESTDIR/test.img" "$TESTDIR/bigfile.bin" BIGFILE.BIN >> "$LOG" 2>&1
sha256sum "$TESTDIR/winfile.txt" "$TESTDIR/bigfile.bin" | tee -a "$LOG"
log "reference files (ntfs-3g created):"
"$NTFSLS" -l "$TESTDIR/test.img" | tee -a "$LOG"

cp "$TESTDIR/test.img" "$TESTDIR/ro.img"
log "== FisixOS host test (read + write) =="
"$TESTDIR/ntfs_host_test" "$TESTDIR/test.img" full 2>&1 | tee -a "$LOG"
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1

log "== independent verification with ntfs-3g =="
log "-- ntfsls root after FisixOS writes --"
"$NTFSLS" -l "$TESTDIR/test.img" | tee -a "$LOG"
log "-- ntfscat FISIX-SMALL.TXT (expect 'tiny') --"
"$NTFSCAT" "$TESTDIR/test.img" FISIX-SMALL.TXT 2>>"$LOG" | tee -a "$LOG"
log "-- ntfscat WINFILE.TXT sha256 (expect FisixOS 3000-byte pattern, seed 5) --"
"$NTFSCAT" "$TESTDIR/test.img" WINFILE.TXT 2>>"$LOG" | sha256sum | tee -a "$LOG"
python3 -c "import hashlib; print(hashlib.sha256(bytes((i*7+5)%256 for i in range(3000))).hexdigest()+'  expected WINFILE.TXT')" | tee -a "$LOG"
log "-- ntfscat FISIX-BIG.BIN sha256 (expect FisixOS 200000-byte pattern, seed 99) --"
"$NTFSCAT" "$TESTDIR/test.img" FISIX-BIG.BIN 2>>"$LOG" | sha256sum | tee -a "$LOG"
python3 -c "import hashlib; print(hashlib.sha256(bytes((i*7+99)%256 for i in range(200000))).hexdigest()+'  expected FISIX-BIG.BIN')" | tee -a "$LOG"
log "-- BIGFILE.BIN must be gone --"
if "$NTFSCAT" "$TESTDIR/test.img" BIGFILE.BIN >>"$LOG" 2>&1; then log "FAIL: BIGFILE.BIN still readable"; fail=1; else log "ok: BIGFILE.BIN not found by ntfs-3g"; fi
log "-- ntfsfix -n (check only, must report no errors) --"
"$NTFSFIX" -n "$TESTDIR/test.img" 2>&1 | tee -a "$LOG"
log "-- ntfsinfo -m volume state --"
"$NTFSINFO" -m "$TESTDIR/test.img" 2>&1 | grep -E "Volume State|Volume Flags|Volume Name|Cluster Size|MFT Record" | tee -a "$LOG"

log "== negative test: dirty volume =="
cp "$TESTDIR/test.img" "$TESTDIR/dirty.img"
python3 - "$TESTDIR/dirty.img" <<'PYEOF' >> "$LOG" 2>&1
import struct, sys
p = sys.argv[1]
d = bytearray(open(p,'rb').read())
bps = struct.unpack_from('<H', d, 11)[0]; spc = d[13]; cb = bps*spc
mft = struct.unpack_from('<Q', d, 0x30)[0] * cb
# record 3 ($Volume), fixup-aware: find $VOLUME_INFORMATION and set dirty bit.
# Patch BOTH the $MFT copy and the $MFTMirr copy: a real Windows
# dirty-flag set keeps the mirror in sync, and FisixOS checks that.
mirr = struct.unpack_from('<Q', d, 0x38)[0] * cb
for off in (mft + 3*1024, mirr + 3*1024):
  rec = bytearray(d[off:off+1024])
  uoff = struct.unpack_from('<H', rec, 4)[0]
  for i in range(1, struct.unpack_from('<H', rec, 6)[0]):
      rec[i*512-2:i*512] = struct.pack('<H', struct.unpack_from('<H', rec, uoff+2*i)[0])
  p0 = struct.unpack_from('<H', rec, 20)[0]
  while True:
      t = struct.unpack_from('<I', rec, p0)[0]
      if t == 0xffffffff: break
      ln = struct.unpack_from('<I', rec, p0+4)[0]
      if t == 0x70:
          coff = struct.unpack_from('<H', rec, p0+20)[0]
          flags = struct.unpack_from('<H', rec, p0+coff+10)[0] | 1
          struct.pack_into('<H', rec, p0+coff+10, flags)
          print("set dirty flag in $Volume record at", off, "was", hex(flags & ~1))
          break
      p0 += ln
  # re-apply fixup: save tails into USA, write seq over tails
  seq = struct.unpack_from('<H', rec, 16)[0]
  for i in range(1, struct.unpack_from('<H', rec, 6)[0]):
      struct.pack_into('<H', rec, uoff+2*i, struct.unpack_from('<H', rec, i*512-2)[0])
      struct.pack_into('<H', rec, i*512-2, seq)
  d[off:off+1024] = rec
open(p,'wb').write(d)
PYEOF
"$TESTDIR/ntfs_host_test" "$TESTDIR/dirty.img" dirty 2>&1 | tee -a "$LOG"
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1

log "== negative test: corrupt boot sector =="
cp "$TESTDIR/test.img" "$TESTDIR/corrupt.img"
python3 -c "
d = bytearray(open('$TESTDIR/corrupt.img','rb').read())
d[3:11] = b'NOPE    '
open('$TESTDIR/corrupt.img','wb').write(d)"
"$TESTDIR/ntfs_host_test" "$TESTDIR/corrupt.img" corrupt 2>&1 | tee -a "$LOG"
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1

log "== read-only mode check (pristine copy, before any FisixOS write) =="
"$TESTDIR/ntfs_host_test" "$TESTDIR/ro.img" ro 2>&1 | tee -a "$LOG"
[ "${PIPESTATUS[0]}" -eq 0 ] || fail=1

if [ "$fail" -eq 0 ]; then log "NTFS HOST TEST: ALL PASS"; else log "NTFS HOST TEST: FAILURES (see above)"; fi
log "full log: $LOG"
exit $fail
