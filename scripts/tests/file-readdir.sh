#!/usr/bin/env bash
#
# Syscall 24 (readdir) lists a directory through the real ABI. Each call takes a path, a cursor
# (0 to start, then the value the last call returned) and a 280-byte struct rorthox_dirent to
# fill; it returns the next cursor, 0 at the end or a negative error.
#
# scripts/tests/lib/readdir-fixtures.py makes the images with mtools: readdir.img is bin/os.bin
# plus fstest.elf, 'Long root.txt' and the directory ldir (a short name, a deleted entry, a hidden
# long name, a long name and a system file; the root keeps its volume label RORTHOX). The expected
# listings come from mdir and mattrib, and the expected cursors from the raw directory records,
# not from the kernel's code. perf.img has a directory grown to 80 clusters that lie apart.
#
# Host check (scripts/tests/host/file-readdir.c, AddressSanitizer + UndefinedBehaviorSanitizer):
# the real handler (kernel/isr80h/fs.c) and file system code on the image disk model, with a model
# of the program's memory: the end of a directory and the cursor bounds, a cursor inside a long
# name, every byte of an entry set, bad paths, bad output and path pointers (NULL, the kernel,
# read-only, crossing into memory that isn't the program's, unterminated, no NUL in 260 bytes)
# refused before any directory walk with nothing written, every
# allocation and disk read failing in turn, and the directory sectors a full listing of the grown
# directory reads (no rescan from slot 0). Its root and ldir listings must equal mdir's.
#
# QEMU: the shell runs fstest.elf, which lists 0:/ and 0:/ldir from ring 3 and writes every entry
# to the debug log as "# entry <cursor> <size> <attributes> <name> | <short name>" (the listings must
# equal mdir's; fstest checks each entry's fields and the count it was given) and makes the same
# bad-pointer calls through the real checked copies (fstest.elf bad: at cursor 0 and at the end,
# -EFAULT for a bad pointer, -EINVARG for an unterminated path, nothing written). Each run's TAP lines (programs/stdlib/src/tap.h) have no
# "not ok", and its exit status is 0. bin/os.bin must not change.
#
# Needs python3, mtools, fsck.fat. Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=60

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

PROGRAM=programs/fstest/build/fstest.elf
host_begin file-readdir "$PROGRAM"
FIX="$OUT/fixtures"
Q="$OUT/qemu"
rm -rf "$FIX" "$Q"

echo "file-readdir: fixtures"
if python3 -B scripts/tests/lib/readdir-fixtures.py "$FIX" bin/os.bin "$PROGRAM" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built by mtools" "$OUT/fixtures.txt" "built" line
while read -r image clusters; do
    fsck_clean "fsck.fat: $image is clean" "$FIX/$image" "$clusters" "$OUT/fsck-${image%.img}.log"
done < "$FIX/counts.txt"
sed 's/^/  expected | /' "$FIX/root.txt" "$FIX/ldir.txt" 2> /dev/null || true

# same <what> <expected> <got>: the listing <got> is exactly <expected>.
same() {
    if [ -s "$2" ] && cmp -s "$2" "$3"; then echo same > "$3.verdict"; else
        echo different > "$3.verdict"
        diff "$2" "$3" 2> /dev/null | head -n 12 | sed 's/^/  /' || true
    fi
    check "$1" "$3.verdict" "same" line
}
# not_listed <what> <listing>: no '.', '..', volume label or deleted file in the listing (as a
# name or a short name).
not_listed() {
    awk -F' [|] ' '{ n = $1; sub(/^entry [0-9]+ [0-9]+ [0-9]+ /, "", n); print "<" n ">"; print "<" $2 ">" }' "$2" \
        > "$2.names" 2> /dev/null || true
    for name in . .. RORTHOX gone.txt GONE.TXT; do
        check "$1: '$name' not listed" "$2.names" "<$name>" absent
    done
}

echo "file-readdir: host check"
# The host check fills the stack to find entry bytes the kernel doesn't set: keep the handler's
# locals on the real stack (no AddressSanitizer fake stack).
HOST_ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=0 host_check check $HOST_UBSAN -- \
    scripts/tests/host/file-readdir.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/isr80h/fs.c kernel/fs/path.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- "$FIX"
check "host check: every part passed" "$HOST_LOG" "file-readdir host check: 0 of"
host_cases "host check" "checks" listing cursor paths pointers failures reads
same "host: root listing equals mdir's"        "$FIX/root.txt" "$FIX/host-root.txt"
same "host: ldir listing equals mdir's"        "$FIX/ldir.txt" "$FIX/host-ldir.txt"
same "host: LDIR (other case) lists ldir"      "$FIX/ldir.txt" "$FIX/host-ldir-upper.txt"
not_listed "host: root" "$FIX/host-root.txt"
not_listed "host: ldir" "$FIX/host-ldir.txt"

echo "file-readdir: QEMU"
mkdir -p "$Q"
cp "$FIX/readdir.img" "$Q/readdir.img"
root_count=$(grep -c . "$FIX/root.txt" 2> /dev/null || echo 0)
ldir_count=$(grep -c . "$FIX/ldir.txt" 2> /dev/null || echo 0)
# fstest <tag> <arguments>: run "fstest.elf <arguments>"; its log lines go to $Q/<tag>.log, its status to $Q/<tag>.status, its
# entries to $Q/<tag>.txt.
fstest() {
    local tag="$1"
    shift
    track_program fstest.elf
    type_line "fstest.elf $*"
    end_program "$RUN_TIMEOUT" || true
    cp "$Q_RUN_LOG" "$Q/$tag.log"
    echo "status=$Q_STATUS" > "$Q/$tag.status"
    sed -n 's/^# entry /entry /p' "$Q/$tag.log" > "$Q/$tag.txt"
}
qemu_start "$Q/readdir.img" "$Q"
if wait_shell "$BOOT_TIMEOUT"; then
    fstest root list 0:/ "$root_count"
    wait_shell "$RUN_TIMEOUT" && fstest ldir list 0:/ldir "$ldir_count" || true
    wait_shell "$RUN_TIMEOUT" && fstest bad bad 0:/ldir || true
    after=none
    if wait_shell "$RUN_TIMEOUT" && run_program "blank.elf after" "$RUN_TIMEOUT"; then after=$Q_STATUS; fi
    echo "status=$after" > "$Q/after.status"
fi
qemu_stop || true
[ -f "$Q/after.status" ] || echo "status=none" > "$Q/after.status"
for t in root ldir bad; do [ -f "$Q/$t.log" ] || : > "$Q/$t.log"; [ -f "$Q/$t.status" ] || echo "status=none" > "$Q/$t.status"; done

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
tap_check "QEMU: fstest listed $root_count root entries, every one well formed" "$Q/root.log"
tap_check "QEMU: fstest listed $ldir_count ldir entries, every one well formed" "$Q/ldir.log"
tap_check "QEMU: every bad pointer refused, nothing written" "$Q/bad.log"
for t in root ldir bad; do check "QEMU: fstest $t exited with status 0" "$Q/$t.status" "status=0" line; done
check "QEMU: blank.elf runs afterwards (the shell has the keyboard back)" "$Q/after.status" "status=0" line
same "QEMU: root listing equals mdir's" "$FIX/root.txt" "$Q/root.txt"
same "QEMU: ldir listing equals mdir's" "$FIX/ldir.txt" "$Q/ldir.txt"
not_listed "QEMU: root" "$Q/root.txt"
not_listed "QEMU: ldir" "$Q/ldir.txt"

check_image_unchanged
finish file-readdir
