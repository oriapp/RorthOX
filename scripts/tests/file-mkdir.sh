#!/usr/bin/env bash
#
# Syscall 22, rorthox_mkdir(path): create one empty directory with a short or ASCII long name in an
# existing directory (never missing parents). A name that exists (as a file or a directory, by its
# long name or its alias, in any letter case) or whose alias is the volume label's is -EISTKN, a
# missing parent -ENOENT, a file used as a parent -EIO, a read-only parent -ERDONLY, the root, "."
# and ".." -EINVARG, no room -ENOSPC.
#
# scripts/tests/lib/mkdir-image.py makes the image with mtools (bin/os.bin plus fstest.elf; KEEP.TXT,
# d with a file in it, a read-only directory, `full` with every slot of its one cluster used, the
# volume label RORTHOX, root fillers so that a long name's records cross a root sector, and every
# free cluster filled with 0xA5 so a directory cluster that isn't zeroed shows). Everything the guest
# must have done is checked from outside with mtools and raw reads (70 directories: attribute 0x10,
# size 0, a chain ended in both FATs, "." and ".." right, the rest of the cluster zero; the parent
# grown when it was full; a file made through 25 inside a new directory; refused names absent; the
# rest of the volume as it was) and the final image with a strict fsck.fat.
#
# Host check (scripts/tests/host/file-mkdir.c, AddressSanitizer + UndefinedBehaviorSanitizer):
# the real handler (kernel/isr80h/fs.c), handle table (kernel/task/process.c), VFS, fat16.c and
# vfat.c on the image disk model. Only the stack operand and the copy of the path (which must ask
# for exactly 260 bytes) are stand-ins. The order of refusals (operand and path copy, then the path
# syntax, then the file system) with no disk access, every refusal writing nothing and leaking
# nothing, -ENOSPC with no room for the child or for the parent's growth, every allocation, write
# and flush failing in turn; the order of the writes (child cluster, its FAT entry in both FATs, the
# parent's growth, long-name records, the short record last, each flushed) with every crash state of
# every cut checked against "a published name is a directory with a zeroed cluster ended in both
# FATs"; the exported image checked with mkdir-image.py and fsck.fat. A last case on a 512-byte-cluster
# volume (small.img): a 254-character name (21 slots) in a parent with 2 free slots needs two growth
# clusters, and the child directory must be the next free cluster after them, not the second one.
#
# QEMU: the shell runs fstest.elf mkdir, which makes the same calls through the real ABI and the
# real checked copies (fstest.elf is the same program for every kernel: on a kernel without
# syscall 22 its first call returns 0 and it prints "FAIL long name listed"). A guest-state
# rendezvous after the run: fstest has ended and the shell is alone.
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

OUT=${RORTHOX_TEST_ROOT:-build/tests}/file-mkdir
PROGRAM=programs/fstest/build/fstest.elf
FIX="$OUT/fixtures"
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "file-mkdir: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$FIX" "$OUT/qemu"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log

echo "file-mkdir: fixtures"
if python3 -B scripts/tests/lib/mkdir-image.py make "$FIX" bin/os.bin "$PROGRAM" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built by mtools" "$OUT/fixtures.txt" "built" line
read -r image clusters < "$FIX/counts.txt" 2> /dev/null || { image=mkdir.img; clusters=0; }
read -r small_image small_clusters < <(sed -n 2p "$FIX/counts.txt" 2> /dev/null) || true
[ -n "${small_image:-}" ] || { small_image=small.img; small_clusters=0; }
fsck_clean "fsck.fat: the fixture image is clean" "$FIX/$image" "$clusters" "$OUT/fsck-fixture.log"
fsck_clean "fsck.fat: the 512-byte-cluster fixture image is clean" "$FIX/$small_image" "$small_clusters" "$OUT/fsck-small.log"

echo "file-mkdir: host check"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -w -ffunction-sections -fdata-sections \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/file-mkdir.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
        kernel/isr80h/fs.c kernel/task/process.c kernel/fs/file.c kernel/fs/pparser.c kernel/fs/fat/fat16.c \
        kernel/fs/fat/vfat.c kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c \
        -Wl,--gc-sections -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 \
            "$OUT/host-check" "$FIX/before.img" "$OUT/host-export.img" "$FIX/$small_image" "$OUT/host-export-small.img" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed -n '1,40s/^/  /p' "$OUT/host-check.log"
    [ "$(wc -l < "$OUT/host-check.log")" -le 40 ] || tail -n 1 "$OUT/host-check.log" | sed 's/^/  .../'
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0" "$OUT/host-status.txt" "exit=0" line
grep -E "^mkdir host check: [1-9][0-9]* checks, 0 failed$" "$OUT/host-check.log" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"
fsck_clean "fsck.fat: the image the host check exported is clean" "$OUT/host-export.img" "$clusters" "$OUT/fsck-host.log"
fsck_clean "fsck.fat: the 512-byte-cluster image the host check exported is clean" "$OUT/host-export-small.img" "$small_clusters" "$OUT/fsck-host-small.log"
if python3 -B scripts/tests/lib/mkdir-image.py export "$OUT/host-export.img" "$FIX/before.img" > "$OUT/host-inspect.log" 2>&1; then
    echo done > "$OUT/host-inspect.txt"
else
    echo failed > "$OUT/host-inspect.txt"
fi
check "mtools and raw reads: the host check made its directories right" "$OUT/host-inspect.txt" "done" line
check "host export inspection: no FAIL line" "$OUT/host-inspect.log" "FAIL " absent
echo "  host export: $(grep -c "^ok" "$OUT/host-inspect.log" || true) inspection checks ok"
grep "^FAIL" "$OUT/host-inspect.log" | head -n 20 | sed "s/^/  /" || true

echo "file-mkdir: QEMU"
guest_state_setup "$OUT" || { check "kernel symbols for the rendezvous found" "$OUT/symbols.txt" "found" line; finish file-mkdir; }
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"
Q="$OUT/qemu"
mkdir -p "$Q"
cp "$FIX/$image" "$Q/mkdir.img"
cp "$FIX/before.img" "$Q/before.img"

QEMU_FLAGS="${QEMU_FLAGS:-} -gdb unix:$SOCK,server=on,wait=off" qemu_start "$Q/mkdir.img" "$Q"
if wait_screen "${RORTHOX_NAME} v${RORTHOX_VERSION}" "$BOOT_TIMEOUT" &&
        guest_state "$SOCK" "$Q/state-boot.txt" boot timeout="$STATE_TIMEOUT" owner=first save="$Q/shell.txt" screen="$Q/screen-boot.txt"; then
    type_line "fstest.elf mkdir"
    if wait_screen_lines "$RUN_TIMEOUT" "regex:(> )?fstest: mkdir (PASS|FAIL.*)"; then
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
grep -E "fstest: mkdir" "$Q/lines-run.txt" 2> /dev/null | sed 's/^/  /' || true
check "QEMU: fstest mkdir made every call as the contract says" "$Q/lines-run.txt" "fstest: mkdir PASS" line
check "QEMU: no mkdir case failed" "$Q/screen-run.txt" "fstest: mkdir FAIL" absent

echo "file-mkdir: the image, from outside"
if python3 -B scripts/tests/lib/mkdir-image.py inspect "$Q" > "$Q/inspect.log" 2>&1; then
    echo done > "$Q/inspect.txt"
else
    echo failed > "$Q/inspect.txt"
fi
echo "  $(grep -c "^ok" "$Q/inspect.log" || true) inspection checks ok"
grep "^FAIL" "$Q/inspect.log" | head -n 20 | sed "s/^/  /" || true
check "mtools and raw reads: made, refused, unchanged and allocated as expected" "$Q/inspect.txt" "done" line
check "inspection: no FAIL line" "$Q/inspect.log" "FAIL " absent
fsck_clean "fsck.fat: the image the guest left is clean" "$Q/mkdir.img" "$clusters" "$OUT/fsck-final.log"

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish file-mkdir
