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
# syscall 25 its first call returns 0 and it prints "FAIL initial handle 0"). A guest-state
# rendezvous after the run: fstest has ended and the shell is alone. Then mtools finds what was
# created (right bytes), not what was refused, the read-only file and the label untouched, the full
# directory grown from one cluster to two with the old records as they were, fsck.fat -n clean
# (exit 0 and only the two normal lines).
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

OUT=${RORTHOX_TEST_ROOT:-build/tests}/file-open-long
PROGRAM=programs/fstest/build/fstest.elf
FIX="$OUT/fixtures"
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "file-open-long: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$FIX" "$OUT/qemu"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log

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
host_status="not built"
if "$HOST_CC" -std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -w -ffunction-sections -fdata-sections \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/file-open-long.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
        kernel/isr80h/fs.c kernel/task/process.c kernel/fs/file.c kernel/fs/pparser.c kernel/fs/fat/fat16.c \
        kernel/fs/fat/vfat.c kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c \
        -Wl,--gc-sections -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 \
            "$OUT/host-check" "$FIX/before.img" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed -n '1,40s/^/  /p' "$OUT/host-check.log"
    [ "$(wc -l < "$OUT/host-check.log")" -le 40 ] || tail -n 1 "$OUT/host-check.log" | sed 's/^/  .../'
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0" "$OUT/host-status.txt" "exit=0" line
grep -E "^file-open-long host check: [1-9][0-9]* checks, 0 failed$" "$OUT/host-check.log" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"

echo "file-open-long: QEMU"
guest_state_setup "$OUT" || { check "kernel symbols for the rendezvous found" "$OUT/symbols.txt" "found" line; finish file-open-long; }
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"
Q="$OUT/qemu"
mkdir -p "$Q"
cp "$FIX/$image" "$Q/open-long.img"
cp "$FIX/before.img" "$Q/before.img"

QEMU_FLAGS="${QEMU_FLAGS:-} -gdb unix:$SOCK,server=on,wait=off" qemu_start "$Q/open-long.img" "$Q"
if wait_screen "${RORTHOX_NAME} v${RORTHOX_VERSION}" "$BOOT_TIMEOUT" &&
        guest_state "$SOCK" "$Q/state-boot.txt" boot timeout="$STATE_TIMEOUT" owner=first save="$Q/shell.txt" screen="$Q/screen-boot.txt"; then
    type_line "fstest.elf open-long"
    if wait_screen_lines "$RUN_TIMEOUT" "regex:(> )?fstest: open-long (PASS|FAIL.*)"; then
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
grep -E "fstest: open-long" "$Q/lines-run.txt" 2> /dev/null | sed 's/^/  /' || true
check "QEMU: fstest open-long made every call as the contract says" "$Q/lines-run.txt" "fstest: open-long PASS" line
check "QEMU: no open-long case failed" "$Q/screen-run.txt" "fstest: open-long FAIL" absent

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

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish file-open-long
