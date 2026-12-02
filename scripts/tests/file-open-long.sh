#!/usr/bin/env bash
#
# Syscall 25, rorthox_open_long(path, mode): open (or create, or truncate) a file by an ASCII long
# name. Handles 1-16 are the same as 13's; reading, writing, seeking, stat and close (14-18) work
# on them; creation may grow a subdirectory; directories are refused in every mode.
#
# scripts/tests/lib/open-long-image.py makes the image with mtools (bin/os.bin plus fstest.elf, the
# directories full and d, the read-only RO.TXT, the volume label RORTHOX; in full every slot of its
# one cluster is used, so the next name has to grow it). Everything the guest must have done is
# checked from outside with mtools and raw reads, and the final image with a strict fsck.fat.
#
# Host check (scripts/tests/host/file-open-long.c, AddressSanitizer + UndefinedBehaviorSanitizer):
# the real handler (kernel/isr80h/fs.c), handle table (kernel/task/process.c), VFS, fat16.c and
# vfat.c on the image disk model. Only the stack operands and the copy of the path (which must ask
# for exactly 260 bytes) are stand-ins. The order of refusals (operands and path copy, then the
# handle: the 17th open, then the path syntax, then the file system), the extended policy reaching
# the VFS, every error from below leaving the slot free and nothing allocated, the longest path
# (259 characters) and 260 or more (refused before anything), directories and the root in every
# mode, the volume label (read: -ENOENT; write and append: -EISTKN) and `.`/`..` never opened or
# created, the read-only file, growth of the full directory, 13 still refusing long names and still
# unable to grow a directory, 16 handles in use, and every allocation failing in turn (also on
# the way to growing the directory, then a retry that works).
#
# QEMU: the shell runs fstest.elf open-long, which makes the same calls through the real ABI and
# the real checked copies (fstest.elf is the same program for every kernel: on a kernel without
# syscall 25 its first call returns 0 and it reports "not ok 1 open-long # initial handle"
# (the results are TAP lines on the debug log, programs/stdlib/src/tap.h). Then mtools finds what was
# created (right bytes), not what was refused, the read-only file and the label untouched, the full
# directory grown from one cluster to two with the old records as they were, fsck.fat -n clean
# (exit 0 and only the two normal lines).
#
# Needs python3, mtools, fsck.fat. Env: HOST_CC=cc   HOST_OPT=-O0 (the host check's optimization)
# BOOT_TIMEOUT=60   RUN_TIMEOUT=120   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh
. ./scripts/tests/lib/fstest.sh

PROGRAM=programs/fstest/build/fstest.elf
host_begin file-open-long "$PROGRAM"
FIX="$OUT/fixtures"
Q="$OUT/qemu"
rm -rf "$FIX" "$Q"

echo "file-open-long: fixtures"
if python3 -B scripts/tests/lib/open-long-image.py make "$FIX" bin/os.bin "$PROGRAM" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built by mtools" "$OUT/fixtures.txt" "built" line
read -r image clusters < "$FIX/counts.txt" 2> /dev/null || { image=open-long.img; clusters=0; }
fsck_clean "fsck.fat: the fixture image is clean" "$FIX/$image" "$clusters" "$OUT/fsck-fixture.log"

echo "file-open-long: host check"
host_check check -ffunction-sections -fdata-sections $HOST_UBSAN -- \
    scripts/tests/host/file-open-long.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/isr80h/fs.c kernel/task/process.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -Wl,--gc-sections -- \
    "$FIX/before.img"
grep -E "^file-open-long host check: [1-9][0-9]* checks, 0 failed$" "$HOST_LOG" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"

echo "file-open-long: QEMU"
mkdir -p "$Q"
cp "$FIX/$image" "$Q/open-long.img"
cp "$FIX/before.img" "$Q/before.img"
fstest_run "$Q/open-long.img" "$Q" open-long

echo "file-open-long: the image, from outside"
if python3 -B scripts/tests/lib/open-long-image.py inspect "$Q" > "$Q/inspect.log" 2>&1; then
    echo done > "$Q/inspect.txt"
else
    echo failed > "$Q/inspect.txt"
fi
sed 's/^/  /' "$Q/inspect.log"
check "mtools and raw reads: created, refused, unchanged and grown as expected" "$Q/inspect.txt" "done" line
check "inspection: no FAIL line" "$Q/inspect.log" "FAIL " absent
fsck_clean "fsck.fat: the image the guest left is clean" "$Q/open-long.img" "$clusters" "$OUT/fsck-final.log"

check_image_unchanged
finish file-open-long
