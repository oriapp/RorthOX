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
# syscall 21 its first call returns 0 and it prints "FAIL full root"). A guest-state rendezvous
# after the run: fstest has ended and the shell is alone.
#
# Needs python3, mtools, fsck.fat. Env: HOST_CC=cc   HOST_OPT=-O0 (the host check's optimization)
# BOOT_TIMEOUT=60   RUN_TIMEOUT=120   STATE_TIMEOUT=20   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
HOST_OPT="${HOST_OPT:--O0}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
STATE_TIMEOUT="${STATE_TIMEOUT:-20}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/guest-state.sh
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/file-rename
PROGRAM=programs/fstest/build/fstest.elf
IMAGE_TOOL=scripts/tests/lib/rename-call-image.py
FIX="$OUT/fixtures"
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "file-rename: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$FIX" "$OUT/qemu"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log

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
host_status="not built"
if "$HOST_CC" -std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -w -ffunction-sections -fdata-sections \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/file-rename.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
        kernel/isr80h/fs.c kernel/task/process.c kernel/fs/file.c kernel/fs/pparser.c kernel/fs/fat/fat16.c \
        kernel/fs/fat/vfat.c kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c \
        -Wl,--gc-sections -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 \
            "$OUT/host-check" "$FIX/before.img" "$OUT/host-export.img" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed -n '1,40s/^/  /p' "$OUT/host-check.log"
    [ "$(wc -l < "$OUT/host-check.log")" -le 40 ] || tail -n 1 "$OUT/host-check.log" | sed 's/^/  .../'
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0" "$OUT/host-status.txt" "exit=0" line
grep -E "^rename host check: [1-9][0-9]* checks, 0 failed$" "$OUT/host-check.log" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"
fsck_clean "fsck.fat: the image the host check exported is clean" "$OUT/host-export.img" "$clusters" "$OUT/fsck-host.log"

echo "file-rename: QEMU"
guest_state_setup "$OUT" || { check "kernel symbols for the rendezvous found" "$OUT/symbols.txt" "found" line; finish file-rename; }
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"
Q="$OUT/qemu"
mkdir -p "$Q"
cp "$FIX/$image" "$Q/rename.img"
cp "$FIX/before.img" "$Q/before.img"

QEMU_FLAGS="${QEMU_FLAGS:-} -gdb unix:$SOCK,server=on,wait=off" qemu_start "$Q/rename.img" "$Q"
if wait_screen "${RORTHOX_NAME} v${RORTHOX_VERSION}" "$BOOT_TIMEOUT" &&
        guest_state "$SOCK" "$Q/state-boot.txt" boot timeout="$STATE_TIMEOUT" owner=first save="$Q/shell.txt" screen="$Q/screen-boot.txt"; then
    type_line "fstest.elf rename"
    if wait_screen_lines "$RUN_TIMEOUT" "regex:(> )?fstest: rename (PASS|FAIL.*)"; then
        guest_state "$SOCK" "$Q/state-run.txt" run timeout="$STATE_TIMEOUT" owner=first shell="$Q/shell.txt" screen="$Q/screen-run.txt" || true
    fi
fi
qemu_stop || true

check "kernel symbols for the rendezvous found" "$OUT/symbols.txt" "found" line
check "boot: kernel reached the end of init (debugcon)" "$Q/debugcon.log" "Thats cool"
check "boot: no kernel panic (debugcon)" "$Q/debugcon.log" "PANIC" absent
for tag in boot run; do
    check "$tag: stopped at the shell's getkey"   "$Q/state-$tag.txt" "PASS ${tag}_rendezvous" line
    check "$tag: the shell is the only task"      "$Q/state-$tag.txt" "PASS ${tag}_task_count" line
    check "$tag: the shell owns the keyboard"     "$Q/state-$tag.txt" "PASS ${tag}_keyboard_owner" line
done
check "run: the same shell task" "$Q/state-run.txt" "PASS run_same_shell" line
sed 's/^> //' "$Q/screen-run.txt" > "$Q/lines-run.txt" 2> /dev/null || true
grep -E "fstest: rename" "$Q/lines-run.txt" 2> /dev/null | sed 's/^/  /' || true
check "QEMU: fstest rename made every call as the contract says" "$Q/lines-run.txt" "fstest: rename PASS" line
check "QEMU: no rename case failed" "$Q/screen-run.txt" "fstest: rename FAIL" absent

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

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish file-rename
