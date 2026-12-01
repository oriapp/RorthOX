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
# and unreadable operands refused before any directory walk with nothing written, every
# allocation and disk read failing in turn, and the directory sectors a full listing of the grown
# directory reads (no rescan from slot 0). Its root and ldir listings must equal mdir's.
#
# QEMU: the shell runs fstest.elf, which lists 0:/ and 0:/ldir from ring 3 (the listings must
# equal mdir's, the count is checked by fstest) and makes the same bad-pointer calls through the
# real checked copies (fstest.elf bad: at cursor 0 and at the end, each -EINVARG and nothing
# written). A guest-state rendezvous after each command: fstest has ended and the shell is alone.
# bin/os.bin must not change.
#
# Needs python3, mtools, fsck.fat. Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=60   STATE_TIMEOUT=20

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
STATE_TIMEOUT="${STATE_TIMEOUT:-20}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/guest-state.sh
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/file-readdir
PROGRAM=programs/fstest/build/fstest.elf
FIX="$OUT/fixtures"
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "file-readdir: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$FIX" "$OUT/qemu"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log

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
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/file-readdir.c scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
        kernel/isr80h/fs.c kernel/fs/pparser.c kernel/fs/file.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c \
        kernel/disk/streamer.c kernel/string/string.c kernel/memory/memory.c \
        -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    # The host check fills the stack to find entry bytes the kernel doesn't set: keep the
    # handler's locals on the real stack (no AddressSanitizer fake stack).
    if ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=0 UBSAN_OPTIONS=print_stacktrace=1 \
            "$OUT/host-check" "$FIX" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed -n '1,40s/^/  /p' "$OUT/host-check.log"
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0" "$OUT/host-status.txt" "exit=0" line
check "host check: every part passed" "$OUT/host-check.log" "file-readdir host check: 0 of 6 parts failed" line
for p in listing cursor paths pointers failures reads; do
    grep -E "^  $p: [1-9][0-9]* checks, 0 failed$" "$OUT/host-check.log" > /dev/null 2>&1 && echo "$p ran" >> "$OUT/parts.txt" || true
    check "host check: $p" "$OUT/parts.txt" "$p ran" line
done
same "host: root listing equals mdir's"        "$FIX/root.txt" "$FIX/host-root.txt"
same "host: ldir listing equals mdir's"        "$FIX/ldir.txt" "$FIX/host-ldir.txt"
same "host: LDIR (other case) lists ldir"      "$FIX/ldir.txt" "$FIX/host-ldir-upper.txt"
not_listed "host: root" "$FIX/host-root.txt"
not_listed "host: ldir" "$FIX/host-ldir.txt"

echo "file-readdir: QEMU"
guest_state_setup "$OUT" || { check "kernel symbols for the rendezvous found" "$OUT/symbols.txt" "found" line; finish file-readdir; }
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"
Q="$OUT/qemu"
mkdir -p "$Q"
cp "$FIX/readdir.img" "$Q/readdir.img"

# type_text <text>: type_line, with ':' too.
type_text() {
    local s="$1" i c key
    for ((i = 0; i < ${#s}; i++)); do
        c="${s:i:1}"
        case "$c" in
            ':') key=shift-semicolon ;;
            ' ') key=spc ;;
            '.') key=dot ;;
            '/') key=slash ;;
            *)   key="$c" ;;
        esac
        qemu_cmd "sendkey $key"
        sleep 0.1
    done
    qemu_cmd "sendkey ret"
}
state() {
    local tag="$1"
    shift
    guest_state "$SOCK" "$Q/state-$tag.txt" "$tag" timeout="$STATE_TIMEOUT" owner=first "$@"
}
# The entry lines fstest printed for the last command, from a screen without prompts (see below).
entries() {
    awk '/fstest\.elf (list|bad) / { n = 0 } /^entry / { line[n++] = $0 }
         END { for (i = 0; i < n; i++) print line[i] }' "$1" > "$2" 2> /dev/null || true
}

# fstest_ended <n>: wait until fstest has ended n times (the kernel's "# end" line in the debug log).
fstest_ended() {
    wait_log '^# end ([^ ]*/)?fstest[.]elf$' "$RUN_TIMEOUT" "$1"
}
# The two counts differ, so each command's last line is fresh on the screen.
root_count=$(grep -c . "$FIX/root.txt" 2> /dev/null || echo 0)
ldir_count=$(grep -c . "$FIX/ldir.txt" 2> /dev/null || echo 0)
[ "$root_count" != "$ldir_count" ] && echo differ > "$OUT/counts.txt" || echo same > "$OUT/counts.txt"
check "root and ldir have different entry counts" "$OUT/counts.txt" "differ" line
QEMU_FLAGS="${QEMU_FLAGS:-} -gdb unix:$SOCK,server=on,wait=off" qemu_start "$Q/readdir.img" "$Q"
if wait_screen "${RORTHOX_NAME} v${RORTHOX_VERSION}" "$BOOT_TIMEOUT" &&
        state boot save="$Q/shell.txt" screen="$Q/screen-boot.txt"; then
    type_text "fstest.elf list 0:/ $root_count"
    if fstest_ended 1 && state root shell="$Q/shell.txt" screen="$Q/screen-root.txt"; then
        type_text "fstest.elf list 0:/ldir $ldir_count"
        if fstest_ended 2 && state ldir shell="$Q/shell.txt" screen="$Q/screen-ldir.txt"; then
            type_text "fstest.elf bad 0:/ldir"
            fstest_ended 3 && state bad shell="$Q/shell.txt" screen="$Q/screen-bad.txt" || true
        fi
    fi
fi
qemu_stop || true

check "kernel symbols for the rendezvous found" "$OUT/symbols.txt" "found" line
check "boot: kernel reached the end of init (debugcon)" "$Q/debugcon.log" "Thats cool"
check "boot: no kernel panic (debugcon)" "$Q/debugcon.log" "PANIC" absent
for tag in boot root ldir bad; do
    check "$tag: stopped at the shell's getkey"   "$Q/state-$tag.txt" "PASS ${tag}_rendezvous" line
    check "$tag: the shell is the only task"      "$Q/state-$tag.txt" "PASS ${tag}_task_count" line
    check "$tag: the shell owns the keyboard"     "$Q/state-$tag.txt" "PASS ${tag}_keyboard_owner" line
    [ "$tag" = boot ] || check "$tag: the same shell task" "$Q/state-$tag.txt" "PASS ${tag}_same_shell" line
done
# The shell prints its "> " when it next runs, which can be in the middle of an fstest line. '>' is in no
# FAT name and in nothing fstest prints, so drop every prompt (a trailing one lost its space on the screen).
for s in root ldir bad; do sed 's/> \{0,1\}//g' "$Q/screen-$s.txt" > "$Q/lines-$s.txt" 2> /dev/null || true; done
entries "$Q/lines-root.txt" "$Q/root.txt"
entries "$Q/lines-ldir.txt" "$Q/ldir.txt"
check "QEMU: fstest listed $root_count root entries"   "$Q/lines-root.txt" "fstest: list $root_count PASS" line
check "QEMU: fstest listed $ldir_count ldir entries"   "$Q/lines-ldir.txt" "fstest: list $ldir_count PASS" line
same "QEMU: root listing equals mdir's" "$FIX/root.txt" "$Q/root.txt"
same "QEMU: ldir listing equals mdir's" "$FIX/ldir.txt" "$Q/ldir.txt"
not_listed "QEMU: root" "$Q/root.txt"
not_listed "QEMU: ldir" "$Q/ldir.txt"
check "QEMU: every bad pointer refused, nothing written" "$Q/lines-bad.txt" "fstest: bad 18 cases PASS" line
check "QEMU: no bad-pointer case failed"                "$Q/screen-bad.txt" "fstest: bad FAIL" absent

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish file-readdir
