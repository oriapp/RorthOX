#!/usr/bin/env bash
#
# Syscall 23, rorthox_rmdir(path): remove an empty directory by its short or ASCII long name and
# give its whole chain back. A directory with anything in it, the root, `.`, `..`, files, the volume
# label, read-only directories and directories in a read-only parent are refused, and so is a
# directory that is damaged (its `.` and `..` records wrong, a live record after the end of the
# records, an orphan long-name record, a loop in its chain).
#
# scripts/tests/lib/rmdir-image.py makes the image with mtools (bin/os.bin plus fstest.elf; empty
# directories with a short and a long name, a nested one and a nested one with a long name, a
# directory grown to 3 clusters of deleted records, one whose only entry was deleted, directories
# with a live file, a hidden file, a child directory, a read-only empty directory and a read-only
# parent, the volume label RORTHOX, and one directory with an orphan long-name record planted in
# its third slot). Everything the guest must have done is checked from outside with mtools and raw
# reads (every record of every removed directory marked 0xE5, every cluster of its chain free in
# both FATs and nothing else freed, the rest of the volume as it was) and the final image with a
# strict fsck.fat. The planted orphan makes the raw fixture an image that fsck.fat -n reports
# (exit 1, that finding only): that is asserted, and the clean fsck checks run on a copy with the
# planted record deleted.
#
# Host check (scripts/tests/host/file-rmdir.c, AddressSanitizer + UndefinedBehaviorSanitizer): the
# real handler (kernel/isr80h/fs.c), handle table (kernel/task/process.c), VFS, fat16.c and
# vfat.c on the image disk model. Only the stack operand and the copy of the path (which must ask
# for exactly 260 bytes) are stand-ins. The order of refusals (operand and path copy, then the path
# syntax with no disk access, then the file system), the root, `.`, `..`, the label (-ENOENT),
# read-only targets, open directories, non-empty ones (-EISTKN) and 19 crafted damaged directories
# (-EIO), all of them writing nothing and leaking nothing; every allocation, write and flush
# failing in turn; the order of the writes (short record, long-name records, FAT 1, FAT 2, each
# flushed) with every crash state of every cut checked against "a freed cluster means the name is
# gone"; mkdir and rmdir of 63 children giving the clusters back exactly; the exported image
# checked with the same inspection and fsck.fat.
#
# QEMU: the shell runs fstest.elf rmdir, which makes the same calls through the real ABI and the
# real checked copies (fstest.elf is the same program for every kernel: on a kernel without
# syscall 23 its first call returns 0 and it prints "FAIL short name"). A guest-state rendezvous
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

OUT=${RORTHOX_TEST_ROOT:-build/tests}/file-rmdir
PROGRAM=programs/fstest/build/fstest.elf
FIX="$OUT/fixtures"
IMAGE_TOOL=scripts/tests/lib/rmdir-image.py
# Removed by the guest and by the host check: the names the inspection expects gone.
REMOVED="EMPTY,An empty directory with a long name,d/inner,d/A nested empty directory,grown,deleted,sub/child,sub"
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "file-rmdir: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$FIX" "$OUT/qemu"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log "$OUT"/*.img "$OUT"/*.diag

echo "file-rmdir: fixtures"
if python3 -B "$IMAGE_TOOL" make "$FIX" bin/os.bin "$PROGRAM" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built by mtools" "$OUT/fixtures.txt" "built" line
read -r image clusters < "$FIX/counts.txt" 2> /dev/null || { image=rmdir.img; clusters=0; }
printf '%s\n' 'Orphaned long file name part "orphan"' '  Auto-deleting.' '' 'Leaving filesystem unchanged.' > "$OUT/orphan.diag"
fsck_expect "fsck.fat: the raw fixture shows the planted orphan name and nothing else, exit 1" "$FIX/$image" "$clusters" 1 \
    "$OUT/fsck-fixture-raw.log" "$OUT/orphan.diag"
python3 -B "$IMAGE_TOOL" fsckcopy "$FIX/$image" "$OUT/fixture-fsck.img" || true
fsck_clean "fsck.fat: the fixture is clean without the planted record" "$OUT/fixture-fsck.img" "$clusters" "$OUT/fsck-fixture.log"

echo "file-rmdir: host check"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -w -ffunction-sections -fdata-sections \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/file-rmdir.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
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
grep -E "^rmdir host check: [1-9][0-9]* checks, 0 failed$" "$OUT/host-check.log" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"
if python3 -B "$IMAGE_TOOL" check "$OUT/host-export.img" "$FIX/before.img" "$REMOVED" > "$OUT/host-inspect.log" 2>&1; then
    echo done > "$OUT/host-inspect.txt"
else
    echo failed > "$OUT/host-inspect.txt"
fi
grep -v '^ok' "$OUT/host-inspect.log" | sed 's/^/  /' || true
check "host export: removed, refused, unchanged and freed as expected" "$OUT/host-inspect.txt" "done" line
check "host export inspection: no FAIL line" "$OUT/host-inspect.log" "FAIL " absent
python3 -B "$IMAGE_TOOL" fsckcopy "$OUT/host-export.img" "$OUT/host-export-fsck.img" || true
fsck_clean "fsck.fat: the image the host check exported is clean without the planted record" "$OUT/host-export-fsck.img" "$clusters" "$OUT/fsck-host.log"

echo "file-rmdir: QEMU"
guest_state_setup "$OUT" || { check "kernel symbols for the rendezvous found" "$OUT/symbols.txt" "found" line; finish file-rmdir; }
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"
Q="$OUT/qemu"
mkdir -p "$Q"
cp "$FIX/$image" "$Q/rmdir.img"
cp "$FIX/before.img" "$Q/before.img"

QEMU_FLAGS="${QEMU_FLAGS:-} -gdb unix:$SOCK,server=on,wait=off" qemu_start "$Q/rmdir.img" "$Q"
if wait_screen "${RORTHOX_NAME} v${RORTHOX_VERSION}" "$BOOT_TIMEOUT" &&
        guest_state "$SOCK" "$Q/state-boot.txt" boot timeout="$STATE_TIMEOUT" owner=first save="$Q/shell.txt" screen="$Q/screen-boot.txt"; then
    type_line "fstest.elf rmdir"
    if wait_screen_lines "$RUN_TIMEOUT" "regex:(> )?fstest: rmdir (PASS|FAIL.*)"; then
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
grep -E "fstest: rmdir" "$Q/lines-run.txt" 2> /dev/null | sed 's/^/  /' || true
check "QEMU: fstest rmdir made every call as the contract says" "$Q/lines-run.txt" "fstest: rmdir PASS" line
check "QEMU: no rmdir case failed" "$Q/screen-run.txt" "fstest: rmdir FAIL" absent

echo "file-rmdir: the image, from outside"
if python3 -B "$IMAGE_TOOL" inspect "$Q" > "$Q/inspect.log" 2>&1; then
    echo done > "$Q/inspect.txt"
else
    echo failed > "$Q/inspect.txt"
fi
grep -v '^ok' "$Q/inspect.log" | sed 's/^/  /' || true
echo "  inspection: $(grep -c '^ok' "$Q/inspect.log" || true) ok, $(grep -c '^FAIL' "$Q/inspect.log" || true) FAIL"
check "mtools and raw reads: removed, refused, unchanged and freed as expected" "$Q/inspect.txt" "done" line
check "inspection: no FAIL line" "$Q/inspect.log" "FAIL " absent
python3 -B "$IMAGE_TOOL" fsckcopy "$Q/rmdir.img" "$OUT/final-fsck.img" || true
fsck_clean "fsck.fat: the image the guest left is clean without the planted record" "$OUT/final-fsck.img" "$clusters" "$OUT/fsck-final.log"
fsck_expect "fsck.fat: the image the guest left still shows only the planted orphan name, exit 1" "$Q/rmdir.img" "$clusters" 1 \
    "$OUT/fsck-final-raw.log" "$OUT/orphan.diag"

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish file-rmdir
