#!/usr/bin/env bash
#
# Syscall 21, rorthox_rename(oldpath, newpath): rename a file or directory, or move it to another
# directory, by its short or ASCII long name, to the complete new name. It never replaces a name
# that exists (including the volume label), refuses read-only objects, open files, the root and a
# directory moved into its own subtree, and settles every refusal before it writes anything.
#
# scripts/tests/lib/rename-call-image.py makes the image with mtools (bin/os.bin plus fstest.elf; a
# short and a long named file, a read-only file, nested directories, a directory with a long name,
# a read-only directory, a directory with a file for an open handle, empty files until exactly two
# root slots are free, every free cluster filled with 0xA5, the volume label RORTHOX). What the
# guest must have done is checked from outside with mtools and raw reads (old slots tombstoned
# with 0xE5 and nothing else changed, new names and aliases, record bytes, stamps and chains kept,
# `..` of every moved directory, both FATs equal, refused objects unchanged in place, no other
# cluster changed, file contents), and the final image with a strict fsck.fat.
#
# Host check (scripts/tests/host/file-rename.c, AddressSanitizer + UndefinedBehaviorSanitizer):
# the real handler (kernel/isr80h/fs.c), handle table (kernel/task/process.c), VFS, fat16.c and
# vfat.c on the image disk model. Only the two stack operands and the copies of the paths (each must
# ask for exactly 260 bytes, the old path from operand 0 first, the new path from operand 1 second)
# are stand-ins. A failing copy of either path before any lookup (the new path's buffer then holds
# a valid name, which must not be used), the path syntax of both paths with no disk access, every
# refusal writing nothing and leaking nothing (missing source, label as source and as destination,
# existing names by short, long, alias and case, read-only objects, a directory into itself,
# open files, no room in the root: the image is byte for byte as it was), every allocation failing
# in turn, moves with the old slots gone and the new alias live, and the exported image checked
# with fsck.fat. The order of the writes and the crash states belong to fat-rename.
#
# QEMU: the shell runs fstest.elf rename, which makes the same calls through the real ABI and the
# real checked copies (fstest.elf is the same program for every kernel: on a kernel without
# syscall 21 its first call returns 0 and it reports "not ok 1 rename # full root"
# (the results are TAP lines on the debug log, programs/stdlib/src/tap.h).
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
host_begin file-rename "$PROGRAM"
IMAGE_TOOL=scripts/tests/lib/rename-call-image.py
FIX="$OUT/fixtures"
Q="$OUT/qemu"
rm -rf "$FIX" "$Q"

echo "file-rename: fixtures"
if python3 -B "$IMAGE_TOOL" make "$FIX" bin/os.bin "$PROGRAM" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built by mtools" "$OUT/fixtures.txt" "built" line
read -r image clusters < "$FIX/counts.txt" 2> /dev/null || { image=before.img; clusters=0; }
fsck_clean "fsck.fat: the fixture image is clean" "$FIX/$image" "$clusters" "$OUT/fsck-fixture.log"

echo "file-rename: host check"
host_check check -ffunction-sections -fdata-sections $HOST_UBSAN -- \
    scripts/tests/host/file-rename.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/isr80h/fs.c kernel/task/process.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -Wl,--gc-sections -- \
    "$FIX/before.img" "$OUT/host-export.img"
grep -E "^rename host check: [1-9][0-9]* checks, 0 failed$" "$HOST_LOG" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"
fsck_clean "fsck.fat: the image the host check exported is clean" "$OUT/host-export.img" "$clusters" "$OUT/fsck-host.log"

echo "file-rename: QEMU"
mkdir -p "$Q"
cp "$FIX/$image" "$Q/rename.img"
cp "$FIX/before.img" "$Q/before.img"
fstest_run "$Q/rename.img" "$Q" rename

echo "file-rename: the image, from outside"
if python3 -B "$IMAGE_TOOL" check "$Q/rename.img" "$Q/before.img" > "$Q/inspect.log" 2>&1; then
    echo done > "$Q/inspect.txt"
else
    echo failed > "$Q/inspect.txt"
fi
sed 's/^/  /' "$Q/inspect.log" | tail -n 12
check "mtools and raw reads: moved, refused, unchanged and kept as expected" "$Q/inspect.txt" "done" line
check "inspection: no FAIL line" "$Q/inspect.log" "FAIL " absent
fsck_clean "fsck.fat: the image the guest left is clean" "$Q/rename.img" "$clusters" "$OUT/fsck-final.log"

check_image_unchanged
finish file-rename
