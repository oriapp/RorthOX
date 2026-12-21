#!/usr/bin/env bash
#
# spawn and getpid (docs/processes.md "Starting programs"). The argument block's parser is tested
# on the host by spawn-blocks.sh; this runs the real kernel.
#
# bin/os.bin is copied and given programs/spawntst as spawntst.elf and again as spchild.elf (its
# child modes), taptest.elf, a text file NOTE.TXT and a directory SUB. Two runs at the shell:
#   1. "spawntst.elf refuse": every refusal returns its error, aimed at taptest.elf, which never
#      starts (no "# end" for it); then BACKGROUND children until -EISTKN, which must be every slot
#      but the console shells' and spawntst's (so no refusal took one); they end when spawntst writes GO.TXT.
#   2. "spawntst.elf": two children with argv "report a b" and env X=1 report exactly those and
#      their own pid (the one spawn returned, different each time), a child spawned by a relative
#      path after chdir SUB reports that directory and an empty environment; a key sent while a
#      BACKGROUND child runs reaches the caller, and so does one sent while a BACKGROUND child's
#      foreground child runs (only the keyboard's owner can hand it on); one sent while a
#      foreground child runs reaches the child. The same for syscall 7 and syscall 6: called by a
#      BACKGROUND child they leave the keys with the caller; called by the caller itself, which has
#      the keys, syscall 6 hands them to the new program (its first key), and they come back (the next
#      key, sent once the caller has the keyboard flag again, reaches the caller).
# The kernel heap has as many free blocks at the prompt before the runs as after each (the
# refusals and the children keep nothing). Before spawn every call returns -ENOSYS.
#
# Needs mtools. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=180

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/spawntst/build/spawntst.elf
TAPTEST=programs/taptest/build/taptest.elf
host_begin spawn "$PROGRAM" "$TAPTEST"
IMAGE="$OUT/spawn.img"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" "$PROGRAM" ::spawntst.elf
mcopy -i "$IMAGE" "$PROGRAM" ::spchild.elf
mcopy -i "$IMAGE" "$TAPTEST" ::taptest.elf
printf 'not a program\n' > "$OUT/note.txt"
mcopy -i "$IMAGE" "$OUT/note.txt" ::NOTE.TXT
mmd -i "$IMAGE" ::SUB
max=$(kernel_config RORTHOX_MAX_PROCESSES) && consoles=$(kernel_config RORTHOX_CONSOLES) || { echo "spawn-start: no process limits" >&2; exit 1; }

CHILD_END='^# end ([^ ]*/)?spchild[.]elf$'
# note <name> <file>: the value of the parent's note "# <name> <value>".
note() { sed -n "s/^# $1 \\(-\\?[0-9]*\\)\$/\\1/p" "$2" | tr -d '\r' | head -n 1; }
has() { tr -d '\r' < "$2" | grep -qxF -- "$1"; }
# send_key <round> <key>: the key goes once both programs have written their <round>-th ready marker.
send_key() {
    wait_log '^# ready spchild$' "$RUN_TIMEOUT" "$1" && wait_log '^# ready spawntst$' "$RUN_TIMEOUT" "$1" &&
        qemu_cmd "sendkey $2"
}
# keys_pid <file> <stop> <n>: the pid of the n-th spchild that polled for keys with <stop> ("# keys <pid> <stop>").
keys_pid() { tr -d '\r' < "$1" | awk -v s="$2" -v n="$3" '$1 == "#" && $2 == "keys" && $4 == s && ++c == n { print $3 }'; }
# send_keys: one key per round, each after the programs' ready markers (the r-th marker of each is round r):
# 1 'b' for a BACKGROUND child, 2 'n' for its foreground child, 3 'q' for the program a BACKGROUND child starts
# through syscall 7, 4 'g' for the program the caller starts through syscall 6 (the caller's marker comes after
# that program ended and the keys are back: then 'h' for the caller), 5 'p' for syscall 6 by a BACKGROUND
# child, 6 'f' for the foreground child.
send_keys() {
    send_key 1 b && send_key 2 n && send_key 3 q &&
        wait_log '^# ready spchild$' "$RUN_TIMEOUT" 4 && qemu_cmd "sendkey g" &&
        wait_log '^# ready spawntst$' "$RUN_TIMEOUT" 4 && qemu_cmd "sendkey h" &&
        send_key 5 p && send_key 6 f
}

echo "spawn: refusals, then the successes"
qemu_start "$IMAGE" "$OUT"
counts=()
: > "$OUT/refuse.log"
: > "$OUT/spawn.log"
if wait_shell "$BOOT_TIMEOUT" && n=$(heap_free_blocks); then
    counts+=("$n")
    start_program "spawntst.elf refuse"
    if end_program "$RUN_TIMEOUT"; then
        cp "$Q_RUN_LOG" "$OUT/refuse.log"
        slots=$(note slots "$OUT/refuse.log")
        if wait_log "$CHILD_END" "$RUN_TIMEOUT" "${slots:-1}" && wait_shell "$RUN_TIMEOUT" && n=$(heap_free_blocks); then
            counts+=("$n")
            run_log
            cp "$Q_RUN_LOG" "$OUT/refuse.log"
            start_program "spawntst.elf"
            ends=$(log_count "$CHILD_END")
            if ! send_keys; then
                echo "  a ready marker never came"
            fi
            if end_program "$RUN_TIMEOUT" && wait_log "$CHILD_END" "$RUN_TIMEOUT" $((ends + 12)) &&
                wait_shell "$RUN_TIMEOUT" && n=$(heap_free_blocks); then
                counts+=("$n")
            fi
            run_log
            cp "$Q_RUN_LOG" "$OUT/spawn.log"
        fi
    fi
fi
qemu_stop || true

echo "  free blocks: ${counts[*]:-none} (no run may keep one)"
echo "  slots: ${slots:-none} of $max"
c1=$(note child1 "$OUT/spawn.log") c2=$(note child2 "$OUT/spawn.log") c3=$(note child3 "$OUT/spawn.log")
c4=$(note child4 "$OUT/spawn.log") c5=$(note child5 "$OUT/spawn.log") c6=$(note nested "$OUT/spawn.log")
n7=$(note nested7 "$OUT/spawn.log")
g7=$(keys_pid "$OUT/spawn.log" 0:/STOP5.TXT 1)
g6a=$(keys_pid "$OUT/spawn.log" 0:/STOP6.TXT 1) g6b=$(keys_pid "$OUT/spawn.log" 0:/STOP6.TXT 2)

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
tap_check "refusals: every error as the contract says" "$OUT/refuse.log"
check_that "refusals: taptest.elf never started" \
    test "$(kernel_lines end "$OUT/refuse.log" | grep -cE '(^|/)taptest\.elf$')" = 0
check_that "refusals: children took every slot but the console shells' and spawntst's" test "${slots:-x}" = "$((max - consoles - 1))"
check_that "refusals: every child ended with status 0" \
    test "$(kernel_lines "exit 0" "$OUT/refuse.log" | grep -cE '(^|/)spchild\.elf$')" = "${slots:-x}"
check_that "refusals and their children kept no heap block" test "${#counts[@]}" -ge 2 -a "${counts[0]}" = "${counts[1]:-}"
tap_check "spawn: the caller's results" "$OUT/spawn.log"
check_that "spawn: spawntst.elf exited with status 0" test "$(program_status spawntst.elf "$OUT/spawn.log")" = 0
check_that "the first child reports its argv, env and the pid spawn returned" \
    has "# report $c1 cwd=0:/ argv=spchild.elf,report,a,b env=X=1" "$OUT/spawn.log"
check_that "the second child too, with its own pid" \
    has "# report $c2 cwd=0:/ argv=spchild.elf,report,a,b env=X=1" "$OUT/spawn.log"
check_that "a relative path: the child starts in the caller's directory, with an empty environment" \
    has "# report $c3 cwd=0:/SUB argv=spchild.elf,report,rel env=" "$OUT/spawn.log"
check_that "the BACKGROUND child got no key" has "# report-key $c4 0" "$OUT/spawn.log"
check_that "the BACKGROUND child's foreground child got no key" has "# report-key ${c6:-x} 0" "$OUT/spawn.log"
check_that "the foreground child got the key sent while it ran" has "# report-key $c5 $(printf %d "'f")" "$OUT/spawn.log"
check_that "syscall 7 by a BACKGROUND child started its program" test "${n7:-x}" = 7
check_that "the program syscall 7 started got no key" has "# report-key ${g7:-x} 0" "$OUT/spawn.log"
check_that "the program syscall 6 started, from the keyboard's owner, got the first key" \
    has "# report-key ${g6a:-x} $(printf %d "'g")" "$OUT/spawn.log"
check_that "the program syscall 6 started by a BACKGROUND child got no key" has "# report-key ${g6b:-x} 0" "$OUT/spawn.log"
check_that "the successes kept no heap block" test "${#counts[@]}" -ge 3 -a "${counts[0]}" = "${counts[2]:-}"
check_image_unchanged
finish spawn
