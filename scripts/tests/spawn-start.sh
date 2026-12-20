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
#      foreground child runs reaches the child.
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
            # Each key goes after the child's and the caller's ready markers: the first for the
            # BACKGROUND child, the second for the BACKGROUND child's foreground child, the third
            # for the foreground one.
            if wait_log '^# ready spchild$' "$RUN_TIMEOUT" 1 && wait_log '^# ready spawntst$' "$RUN_TIMEOUT" 1; then
                qemu_cmd "sendkey b"
                if wait_log '^# ready spchild$' "$RUN_TIMEOUT" 2 && wait_log '^# ready spawntst$' "$RUN_TIMEOUT" 2; then
                    qemu_cmd "sendkey n"
                    if wait_log '^# ready spchild$' "$RUN_TIMEOUT" 3 &&
                        wait_log '^# ready spawntst$' "$RUN_TIMEOUT" 3; then
                        qemu_cmd "sendkey f"
                    fi
                fi
            fi
            if end_program "$RUN_TIMEOUT" && wait_log "$CHILD_END" "$RUN_TIMEOUT" $((ends + 7)) &&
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
check_that "the successes kept no heap block" test "${#counts[@]}" -ge 3 -a "${counts[0]}" = "${counts[2]:-}"
check_image_unchanged
finish spawn
