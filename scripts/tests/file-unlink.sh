#!/usr/bin/env bash
#
# Syscall 20, rorthox_unlink(path): remove a file by its short or ASCII long name and give its
# clusters back. Directories, the root, the volume label, read-only files and files in a read-only
# directory are refused, and so is a file that is open (through 13 or 25, by either of its names).
#
# scripts/tests/lib/unlink-image.py makes the image with mtools (bin/os.bin plus fstest.elf; files
# in the root and in d, three long names whose sets cross a directory sector, an empty file, a
# read-only file and directory, the volume label RORTHOX). Everything the guest must have done is
# checked from outside with mtools and raw reads (every slot of every removed name tombstoned with
# 0xE5 and nothing else changed, every cluster of the chains free in both FATs, the rest of the
# volume as it was), and the final image with a strict fsck.fat.
#
# Host check (scripts/tests/host/file-unlink.c, AddressSanitizer + UndefinedBehaviorSanitizer):
# the real handler (kernel/isr80h/fs.c), handle table (kernel/task/process.c), VFS, fat16.c and
# vfat.c on the image disk model. Only the stack operand and the copy of the path (which must ask
# for exactly 260 bytes) are stand-ins. The order of refusals (operand and path copy, then the path
# syntax, then the file system) with no disk access, directories, the root, the label (-ENOENT),
# read-only targets, open files (13 and 25, both names, and the kernel's own handles) and a long
# name that doesn't decode, all of them writing nothing and leaking nothing; every allocation, write
# and flush failing in turn; the order of the writes (short record, long-name records, FAT 1, FAT 2,
# each flushed) with every crash state of every cut checked against "a freed cluster means the name
# is gone"; the name free again afterwards; the exported image checked with fsck.fat.
#
# QEMU: the shell runs fstest.elf unlink, which makes the same calls through the real ABI and the
# real checked copies and reports each result on the debug log (TAP lines, programs/stdlib/src/tap.h;
# fstest.elf is the same program for every kernel: on a kernel without syscall 20 its first call
# returns 0 and it reports "not ok 1 unlink # root file gone").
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
host_begin file-unlink "$PROGRAM"
FIX="$OUT/fixtures"
Q="$OUT/qemu"
rm -rf "$FIX" "$Q"

echo "file-unlink: fixtures"
if python3 -B scripts/tests/lib/unlink-image.py make "$FIX" bin/os.bin "$PROGRAM" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built by mtools" "$OUT/fixtures.txt" "built" line
read -r image clusters < "$FIX/counts.txt" 2> /dev/null || { image=unlink.img; clusters=0; }
fsck_clean "fsck.fat: the fixture image is clean" "$FIX/$image" "$clusters" "$OUT/fsck-fixture.log"

echo "file-unlink: host check"
host_check check -ffunction-sections -fdata-sections $HOST_UBSAN -- \
    scripts/tests/host/file-unlink.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/isr80h/fs.c kernel/task/process.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -Wl,--gc-sections -- \
    "$FIX/before.img" "$OUT/host-export.img"
grep -E "^unlink host check: [1-9][0-9]* checks, 0 failed$" "$HOST_LOG" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"
fsck_clean "fsck.fat: the image the host check exported is clean" "$OUT/host-export.img" "$clusters" "$OUT/fsck-host.log"

echo "file-unlink: QEMU"
mkdir -p "$Q"
cp "$FIX/$image" "$Q/unlink.img"
cp "$FIX/before.img" "$Q/before.img"
fstest_run "$Q/unlink.img" "$Q" unlink

echo "file-unlink: the image, from outside"
if python3 -B scripts/tests/lib/unlink-image.py inspect "$Q" > "$Q/inspect.log" 2>&1; then
    echo done > "$Q/inspect.txt"
else
    echo failed > "$Q/inspect.txt"
fi
sed 's/^/  /' "$Q/inspect.log"
check "mtools and raw reads: removed, refused, unchanged and freed as expected" "$Q/inspect.txt" "done" line
check "inspection: no FAIL line" "$Q/inspect.log" "FAIL " absent
fsck_clean "fsck.fat: the image the guest left is clean" "$Q/unlink.img" "$clusters" "$OUT/fsck-final.log"

check_image_unchanged
finish file-unlink
