#!/usr/bin/env bash
#
# The full-screen editor in 0:/bin (programs/edit), started by bare name through the shell's PATH. What it did is
# read from the disk image (mtools, fsck.fat) and the kernel's "# exit" lines; the editor writes "# ready edit"
# to the debug log each time it waits for a key, and the keys are sent only after the marker they depend on.
# The text rules themselves (limits, CR bytes, the cursor) are the host check edit-buffer.sh.
#
# A copy of bin/os.bin gets RO.TXT ("keep" CRLF "this" LF), marked read-only, BIG.TXT (40,000 bytes) and
# LONG.TXT (below). One session:
#   edit ro.txt        x, Ctrl+S: the save is refused; Ctrl+Q: still running (a third marker), as the text isn't
#                      saved; Ctrl+Q again: exit status 0. Nothing on the image changed (the whole file is compared).
#   edit big.txt       a file over 32 KiB: exit status -EFBIG, and still nothing on the image changed.
#   edit 0:/NOTE.TXT   a new file: hello, Enter, world, Ctrl+S, Ctrl+Q: exit status 0, and NOTE.TXT holds exactly
#                      "hello\nworld\n" (lines joined with LF, a LF after the last line).
#   edit long.txt      LONG.TXT, 180 CRLF lines (4,858 bytes, read in two chunks) with no final newline: Home,
#                      x, Ctrl+S, Ctrl+Q: exit status 0, and LONG.TXT holds x, the lines with LF and a final LF
#                      (4,681 bytes, written in two chunks).
#   edit bin           a directory can't be read: exit status -EISDIR, at once.
# Then fsck.fat -n finds nothing on the image. bin/os.bin must not change.
#
# Needs mtools. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=30

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

host_begin edit
rm -f "$OUT"/*.img "$OUT"/*.out
EISDIR=$(awk '$1 == "#define" && $2 == "EISDIR" { print $3 }' include/rorthox/status.h)
EFBIG=$(awk '$1 == "#define" && $2 == "EFBIG" { print $3 }' include/rorthox/status.h)
[ -n "$EISDIR" ] && [ -n "$EFBIG" ] || { echo "edit: no EISDIR or EFBIG in include/rorthox/status.h" >&2; exit 1; }

IMAGE="$OUT/edit.img"
cp bin/os.bin "$IMAGE"
printf 'keep\r\nthis\n' > "$OUT/ro.txt"
mcopy -i "$IMAGE" "$OUT/ro.txt" ::RO.TXT
mattrib -i "$IMAGE" +r ::RO.TXT
head -c 40000 /dev/zero | tr '\0' 'b' > "$OUT/big.txt"
mcopy -i "$IMAGE" "$OUT/big.txt" ::BIG.TXT
for i in $(seq 1 180); do printf 'line %03d of a longer file\r\n' "$i"; done | head -c -2 > "$OUT/long.txt"
mcopy -i "$IMAGE" "$OUT/long.txt" ::LONG.TXT
cp "$IMAGE" "$OUT/before.img"
printf 'hello\nworld\n' > "$OUT/note.want"
{ printf x; tr -d '\r' < "$OUT/long.txt"; printf '\n'; } > "$OUT/long.want"

# key <name> <ready>: send the key once the editor has written its <ready>-th marker of this run.
key() {
    wait_ready edit "$2" "$RUN_TIMEOUT" && qemu_cmd "sendkey $1"
}
# edit_session <command>: type the command at the shell and track the editor it starts.
edit_session() {
    track_program edit.elf
    type_line "$1"
}

ro_status=none ro_waited=no ro_image=changed big_status=none big_image=changed note_status=none long_status=none
dir_status=none
echo "edit: boot"
qemu_start "$IMAGE" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    edit_session "edit ro.txt"
    if key x 1 && key ctrl-s 2 && key ctrl-q 3 && wait_ready edit 4 "$RUN_TIMEOUT"; then
        ro_waited=yes
        qemu_cmd "sendkey ctrl-q"
    fi
    end_program "$RUN_TIMEOUT" && ro_status=${Q_STATUS:-none}
    cmp -s "$IMAGE" "$OUT/before.img" && ro_image=unchanged

    wait_shell "$RUN_TIMEOUT" || true
    edit_session "edit big.txt"
    end_program "$RUN_TIMEOUT" && big_status=${Q_STATUS:-none}
    cmp -s "$IMAGE" "$OUT/before.img" && big_image=unchanged

    wait_shell "$RUN_TIMEOUT" || true
    edit_session "edit 0:/NOTE.TXT"
    if wait_ready edit 1 "$RUN_TIMEOUT"; then
        type_line hello
        type_text world
        qemu_cmd "sendkey ctrl-s"
        key ctrl-q 13 || true
    fi
    end_program "$RUN_TIMEOUT" && note_status=${Q_STATUS:-none}

    wait_shell "$RUN_TIMEOUT" || true
    edit_session "edit long.txt"
    if key home 1 && key x 2 && key ctrl-s 3; then
        key ctrl-q 4 || true
    fi
    end_program "$RUN_TIMEOUT" && long_status=${Q_STATUS:-none}

    wait_shell "$RUN_TIMEOUT" || true
    edit_session "edit bin"
    end_program "$RUN_TIMEOUT" && dir_status=${Q_STATUS:-none}
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

check_that "read-only file: the first Ctrl+Q after a refused save leaves the editor waiting for keys" test "$ro_waited" = yes
check_that "read-only file: the second Ctrl+Q quits with status 0" test "$ro_status" = 0
check_that "read-only file: the refused save changed nothing on the image" test "$ro_image" = unchanged
mcopy -n -i "$IMAGE" ::RO.TXT "$OUT/ro.out" 2> /dev/null || true
check_that "read-only file: its bytes are the same" cmp -s "$OUT/ro.out" "$OUT/ro.txt"

check_that "file over 32 KiB: exit status -EFBIG" test "$big_status" = "-$EFBIG"
check_that "file over 32 KiB: nothing on the image changed" test "$big_image" = unchanged

check_that "new file: Ctrl+S then Ctrl+Q quits with status 0" test "$note_status" = 0
mcopy -n -i "$IMAGE" ::NOTE.TXT "$OUT/note.out" 2> /dev/null || true
check_that "new file: NOTE.TXT holds hello LF world LF" cmp -s "$OUT/note.out" "$OUT/note.want"

check_that "existing file: Ctrl+S then Ctrl+Q quits with status 0" test "$long_status" = 0
mcopy -n -i "$IMAGE" ::LONG.TXT "$OUT/long.out" 2> /dev/null || true
check_that "existing file: LONG.TXT holds x, then its lines with LF and a final LF" cmp -s "$OUT/long.out" "$OUT/long.want"

check_that "a directory: exit status -EISDIR" test "$dir_status" = "-$EISDIR"

CLUSTERS=$(python3 -B scripts/tests/lib/fat-random-tree.py clusters "$IMAGE")
fsck_clean "fsck.fat: the image is clean" "$IMAGE" "$CLUSTERS" "$OUT/fsck.log"
check_image_unchanged
finish edit
