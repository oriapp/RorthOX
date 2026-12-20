#!/usr/bin/env bash
#
# The programs in 0:/bin that change the disk or read the clocks (rm, mv, mkdir, rmdir, date, uptime), started by
# bare name through the shell's PATH. What a program did is read from the image: after each command the whole tree
# (mdir) must be exactly the one that command should leave, its exit status (the kernel's "# exit" line) is the
# kernel's error for the call that failed (a negative errno), and the image must pass fsck.fat at the end. A
# program stops at its first error: the operands before it are done, the ones after it are not.
#
# A copy of bin/os.bin gets a directory t with a.txt b.txt c.txt f.txt (one line each), a directory d holding inner.txt,
# and an empty directory e. One session, each step with the tree of t it leaves (the rest of the disk never changes):
#   mkdir t/n1 t/n2                 0         both exist
#   mkdir t/n3 t/n1 t/n4            -EEXIST   n3 exists, n4 doesn't
#   rmdir t/n1 t/n2 t/n3            0         all gone
#   rmdir t/d t/e t/f.txt           -ENOTEMPTY d stays, so do e and f.txt (the operands after the error)
#   rmdir t/a.txt, rmdir t/nothing  -ENOTDIR, -ENOENT   nothing changes
#   rm t/a.txt t/nothing t/b.txt    -ENOENT   a.txt gone, b.txt stays
#   rm t/d                          -EISDIR   nothing changes
#   rm t/b.txt                      0
#   mv t/c.txt t/g.txt              0         renamed, same bytes
#   mv t/g.txt t/d                  0         into the directory, as g.txt
#   mv t/f.txt t/d/inner.txt        -EEXIST   nothing changes (never onto an existing file)
#   mv t/nothing t/zzz              -ENOENT
#   mv t/d t/dd                     0         a directory renamed with what it holds
#   mkdir t/h, mv t/h t/dd          0, 0      a directory moved into a directory
#   mv t/f.txt t/e                  0         into the empty directory e
# Then date and uptime: status 0 and one line each in the format, on a clock started with -rtc base=: the date is in
# the 15 minutes after the base.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=30 (per step)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

host_begin coreutils-files
rm -f "$OUT"/*.bin "$OUT"/*.tree
status_code() { awk -v n="$1" '$1 == "#define" && $2 == n { print $3 }' include/rorthox/status.h; }
ENOENT=$(status_code ENOENT) EEXIST=$(status_code EEXIST) EISDIR=$(status_code EISDIR)
ENOTDIR=$(status_code ENOTDIR) ENOTEMPTY=$(status_code ENOTEMPTY)
BASE=2026-11-15T01:02:00

IMAGE="$OUT/coreutils-files.bin"
cp bin/os.bin "$IMAGE"
mmd -i "$IMAGE" ::t ::t/d ::t/e
for f in a b c f; do echo "file $f" > "$OUT/$f.txt"; done
echo inner > "$OUT/inner.txt"
mcopy -i "$IMAGE" "$OUT/a.txt" "$OUT/b.txt" "$OUT/c.txt" "$OUT/f.txt" ::t/
mcopy -i "$IMAGE" "$OUT/inner.txt" ::t/d/

# tree [image]: every path on the disk, one per line, upper case, sorted, directories with a trailing /.
tree() { mdir -/ -b -i "${1:-$IMAGE}" :: | sed 's#^::/##' | tr a-z A-Z | sort; }
tree > "$OUT/base.tree"
# The expected tree: the disk as it was outside t, plus <paths of t...> (relative to t, upper case).
want_tree() {
    { grep -Ev '^T(/|$)' "$OUT/base.tree"; echo "T/"; for p in "$@"; do echo "T/$p"; done; } | sort
}

# step <tag> <command> [screen]: type the command at the shell, wait for the program's end and the shell's next
# prompt; keep its exit status, the tree of the disk now and, for "screen", the screen.
step() {
    local tag="$1"
    qemu_running || return 0
    track_program "${2%% *}.elf"
    Q_STATUS=
    type_line "$2"
    if wait_shell "$RUN_TIMEOUT" && end_program 5; then
        tree > "$OUT/$tag.tree"
        if [ "${3:-}" = screen ]; then screen_dump "$OUT/$tag.bin" && vga_to_text "$OUT/$tag.bin" > "$OUT/$tag.txt"; fi
    fi
    echo "$tag ${Q_STATUS:-none}" >> "$OUT/statuses.txt"
}
status_of() { awk -v t="$1" '$1 == t { print $2 }' "$OUT/statuses.txt"; }

# result <tag> <status> <what> <paths of t...>: the step ended with that status and left exactly that tree.
result() {
    local tag="$1" status="$2" what="$3"
    shift 3
    want_tree "$@" > "$OUT/$tag.want"
    check_that "$what: exit status $status" test "$(status_of "$tag")" = "$status"
    check_that "$what: the disk holds exactly the expected paths" cmp -s "$OUT/$tag.tree" "$OUT/$tag.want"
}

: > "$OUT/statuses.txt"
QEMU_FLAGS="${QEMU_FLAGS:-} -rtc base=$BASE,clock=vm" qemu_start "$IMAGE" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    step mk "mkdir t/n1 t/n2"
    step mkdup "mkdir t/n3 t/n1 t/n4"
    step rmd "rmdir t/n1 t/n2 t/n3"
    step rmdfull "rmdir t/d t/e t/f.txt"
    step rmdfile "rmdir t/a.txt"
    step rmdmiss "rmdir t/nothing"
    step rmmiss "rm t/a.txt t/nothing t/b.txt"
    step rmdir "rm t/d"
    step rm "rm t/b.txt"
    step mv "mv t/c.txt t/g.txt"
    step mvinto "mv t/g.txt t/d"
    step mvexists "mv t/f.txt t/d/inner.txt"
    step mvmiss "mv t/nothing t/zzz"
    step mvdir "mv t/d t/dd"
    step mkh "mkdir t/h"
    step mvdirinto "mv t/h t/dd"
    step mvempty "mv t/f.txt t/e"
    step date "date" screen
    step uptime "uptime" screen
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

A=A.TXT B=B.TXT C=C.TXT F=F.TXT
result mk 0 "mkdir two directories" $A $B $C $F D/ D/INNER.TXT E/ N1/ N2/
result mkdup "-$EEXIST" "mkdir stops at the existing name" $A $B $C $F D/ D/INNER.TXT E/ N1/ N2/ N3/
result rmd 0 "rmdir three directories" $A $B $C $F D/ D/INNER.TXT E/
result rmdfull "-$ENOTEMPTY" "rmdir stops at a directory that holds a file" $A $B $C $F D/ D/INNER.TXT E/
result rmdfile "-$ENOTDIR" "rmdir of a file" $A $B $C $F D/ D/INNER.TXT E/
result rmdmiss "-$ENOENT" "rmdir of a missing name" $A $B $C $F D/ D/INNER.TXT E/
result rmmiss "-$ENOENT" "rm stops at the missing name" $B $C $F D/ D/INNER.TXT E/
result rmdir "-$EISDIR" "rm of a directory" $B $C $F D/ D/INNER.TXT E/
result rm 0 "rm a file" $C $F D/ D/INNER.TXT E/
result mv 0 "mv renames a file" G.TXT $F D/ D/INNER.TXT E/
result mvinto 0 "mv into an existing directory keeps the name" $F D/ D/INNER.TXT D/G.TXT E/
result mvexists "-$EEXIST" "mv onto an existing file" $F D/ D/INNER.TXT D/G.TXT E/
result mvmiss "-$ENOENT" "mv of a missing name" $F D/ D/INNER.TXT D/G.TXT E/
result mvdir 0 "mv renames a directory with its contents" $F DD/ DD/INNER.TXT DD/G.TXT E/
result mkh 0 "mkdir t/h" $F DD/ DD/INNER.TXT DD/G.TXT E/ H/
result mvdirinto 0 "mv of a directory into a directory" $F DD/ DD/INNER.TXT DD/G.TXT DD/H/ E/
result mvempty 0 "mv into an empty directory" DD/ DD/INNER.TXT DD/G.TXT DD/H/ E/ E/F.TXT

# The bytes moved with the files.
check_that "the renamed and moved file has its bytes" test "$(mtype -i "$IMAGE" ::t/dd/g.txt 2> /dev/null)" = "file c"
check_that "the file moved into an empty directory has its bytes" test "$(mtype -i "$IMAGE" ::t/e/f.txt 2> /dev/null)" = "file f"
CLUSTERS=$(python3 -B scripts/tests/lib/fat-random-tree.py clusters "$IMAGE")
fsck_clean "fsck.fat: the image after all of it is clean" "$IMAGE" "$CLUSTERS" "$OUT/fsck.log"

# date and uptime: status 0 and one line in the format; the date is on the clock QEMU was started with.
check_that "date: exit status 0" test "$(status_of date)" = 0
check_that "uptime: exit status 0" test "$(status_of uptime)" = 0
shown=$(grep -xE '[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}' "$OUT/date.txt" 2> /dev/null | tail -n 1 || true)
first=$(date -u -d "$BASE" +%s)
when=$(date -u -d "${shown:-x}" +%s 2> /dev/null || echo 0)
check_that "date: a line YYYY-MM-DD HH:MM:SS in the 15 minutes after the clock's base" test "$when" -ge "$first" -a "$when" -le $((first + 900))
check_that "uptime: a line \"up <days>d <hh>:<mm>:<ss>\"" grep -qxE 'up [0-9]+d [0-9]{2}:[0-9]{2}:[0-9]{2}' "$OUT/uptime.txt"

check_image_unchanged
finish coreutils-files
