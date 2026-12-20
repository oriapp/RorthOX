#!/usr/bin/env bash
#
# How the shell runs programs (docs/processes.md "Shell"): it starts them with spawn and waits for a
# foreground program, a trailing " &" leaves the program in the background, names are looked up in
# the PATH of its environment, "set NAME=value" changes that environment and "$NAME" words expand.
# Everything is read from the debug log: the kernel's "# end" and "# exit" lines, the shell's
# "# ready shell" marker (written right before every prompt) and the test program's own lines.
#
# bin/os.bin is copied and given taptest.elf (programs/taptest) as 0:/taptest.elf, 0:/ronly.elf, 0:/u.elf and
# 0:/T/tonly.elf. Then, in one session:
#   foreground  "taptest.elf nap" (sleeps a second): its "# end" comes before the shell's next
#               ready marker, and it exits with 0
#   background  "taptest.elf nap &": the ready marker comes first, the program's results and its
#               end arrive afterwards
#   .elf        the bare name "ronly" runs 0:/ronly.elf from 0:/ (the default PATH); "tonly" is in
#               0:/T only: nothing runs, the shell asks again
#   set PATH    after "set PATH=0:/T": "tonly" runs 0:/T/tonly.elf and "ronly" no longer runs
#   getenv      a program the shell started reports PATH as 0:/T (the shell's environment)
#   $NAME       after "set X=val", "args $X $NOPE y" reaches the program as "args val y"
#   reaping     one background program more than the kernel keeps exit statuses for (one per process
#               slot), each ending with status 3, in a row: the kernel never has to drop an unread exit
#               status, and a foreground program still ends first
#
# Needs mtools. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=60

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/taptest/build/taptest.elf
host_begin shell-jobs "$PROGRAM"
IMAGE="$OUT/shell-jobs.bin"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" "$PROGRAM" ::taptest.elf
mcopy -i "$IMAGE" "$PROGRAM" ::ronly.elf
mcopy -i "$IMAGE" "$PROGRAM" ::u.elf
mmd -i "$IMAGE" ::T
mcopy -i "$IMAGE" "$PROGRAM" ::T/tonly.elf
# One background program more than the kernel keeps exit statuses for
JOBS=$(($(kernel_config RORTHOX_MAX_PROCESSES || echo -1) + 1))
[ "$JOBS" -gt 1 ] || { echo "shell-jobs: no RORTHOX_MAX_PROCESSES" >&2; exit 1; }

# first_line <ere> <file>: the number of the first line of <file> that matches, or 0.
first_line() { awk -v re="$1" '$0 ~ re { print NR; found = 1; exit } END { if (!found) print 0 }' "$2"; }

# shell_cmd <end name> <command>: type the command and wait for the shell's next prompt. <end name> is the file name
# of the program the command should start (the "# end" line that end_program would wait for). Afterwards Q_RUN_LOG
# holds the log since the command and Q_ENDS_NEW says how many programs ended meanwhile.
shell_cmd() {
    local before
    before=$(log_count '^# end ')
    track_program "$1"
    type_line "$2"
    wait_shell "$RUN_TIMEOUT" || return 1
    run_log
    Q_ENDS_NEW=$(($(log_count '^# end ') - before))
}

echo "shell-jobs: boot"
qemu_start "$IMAGE" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    # A foreground program holds the shell until it ends.
    shell_cmd taptest.elf "taptest.elf nap" || true
    fg_end=$(first_line '^# end ' "$Q_RUN_LOG")
    fg_ready=$(first_line '^# ready shell$' "$Q_RUN_LOG")
    fg_status=$(program_status taptest.elf "$Q_RUN_LOG" || echo none)
    tap_check "foreground: the program's results and plan" "$Q_RUN_LOG"

    # With " &" the shell is ready at once; the program still runs to its end.
    shell_cmd taptest.elf "taptest.elf nap &" || true
    bg_ready=$(first_line '^# ready shell$' "$Q_RUN_LOG")
    end_program "$RUN_TIMEOUT" || true
    bg_end=$(first_line '^# end ' "$Q_RUN_LOG")
    bg_status=$Q_STATUS
    tap_check "background: the program's results and plan" "$Q_RUN_LOG"

    # Background programs that end with a status nobody asked for are reaped before the next prompt: the kernel keeps
    # the exit status of at most RORTHOX_MAX_PROCESSES unread children per parent and logs a warning when it drops
    # one. One more than that in a row (0:/u.elf, a short name to type), then a foreground program still waits for its
    # own end.
    for _ in $(seq "$JOBS"); do
        shell_cmd u.elf "u status &" || true
        end_program "$RUN_TIMEOUT" || true
    done
    shell_cmd u.elf "u pass" || true
    last_status=$(program_status u.elf "$Q_RUN_LOG" || echo none)
    last_end=$(first_line '^# end ' "$Q_RUN_LOG")
    last_ready=$(first_line '^# ready shell$' "$Q_RUN_LOG")

    # The default PATH: 0:/ has ronly.elf, 0:/T is not on it.
    shell_cmd ronly.elf "ronly pass" || true
    ronly_status=$(program_status ronly.elf "$Q_RUN_LOG" || echo none)
    ronly_end=$(kernel_lines end "$Q_RUN_LOG")
    shell_cmd tonly.elf "tonly pass" || true
    tonly_ends=$Q_ENDS_NEW

    # PATH=0:/T: tonly runs, ronly doesn't.
    shell_cmd nothing "set PATH=0:/T" || true
    shell_cmd tonly.elf "tonly pass" || true
    tonly_status=$(program_status tonly.elf "$Q_RUN_LOG" || echo none)
    tonly_end=$(kernel_lines end "$Q_RUN_LOG")
    shell_cmd ronly.elf "ronly pass" || true
    ronly_ends=$Q_ENDS_NEW

    # What a program the shell starts sees: its PATH and the expanded words.
    shell_cmd taptest.elf "0:/taptest.elf env PATH" || true
    env_note=$(grep -a '^# env ' "$Q_RUN_LOG" || echo none)
    shell_cmd nothing "set X=val" || true
    shell_cmd taptest.elf "0:/taptest.elf args \$X \$NOPE y" || true
    args_notes=$(grep -a '^# argv ' "$Q_RUN_LOG" | tr '\n' '|' || true)

fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "foreground: its end came before the shell's next ready marker" test \
    "${fg_end:-0}" -gt 0 -a "${fg_end:-0}" -lt "${fg_ready:-0}"
check_that "foreground: exit status 0" test "${fg_status:-none}" = 0
check_that "background: the ready marker came before the program's end" test \
    "${bg_ready:-0}" -gt 0 -a "${bg_ready:-0}" -lt "${bg_end:-0}"
check_that "background: exit status 0" test "${bg_status:-}" = 0
check_that "ronly (no .elf) runs 0:/ronly.elf from the default PATH, status 0" test \
    "${ronly_end:-}" = "# end 0:/ronly.elf" -a "${ronly_status:-none}" = 0
check_that "tonly, only in 0:/T, runs nothing with the default PATH (the shell asked again)" test "${tonly_ends:-x}" = 0
check_that "after set PATH=0:/T, tonly runs 0:/T/tonly.elf, status 0" test \
    "${tonly_end:-}" = "# end 0:/T/tonly.elf" -a "${tonly_status:-none}" = 0
check_that "after set PATH=0:/T, ronly runs nothing (the shell asked again)" test "${ronly_ends:-x}" = 0
check_that "a program the shell started got the shell's PATH" test "${env_note:-}" = "# env 4 0:/T"
check_that "\$X expands to its value, an unset \$NOPE vanishes, other words stay" test \
    "${args_notes:-}" = "# argv 0 0:/taptest.elf|# argv 1 args|# argv 2 val|# argv 3 y|"
check_that "the $JOBS background programs all ended, with status 3" test \
    "$(kernel_lines exit | grep -c '^# exit 3 ' || true)" = "$JOBS"
check_that "$JOBS background programs in a row: the kernel dropped no unread exit status (the shell reaps them)" test \
    "$(klog_lines "$Q_LOG" | grep -c 'dropping the oldest' || true)" = 0
check_that "after them a foreground program is waited for: its end before the next ready marker, status 0" test \
    "${last_end:-0}" -gt 0 -a "${last_end:-0}" -lt "${last_ready:-0}" -a "${last_status:-none}" = 0
check_image_unchanged
finish shell-jobs
