#!/usr/bin/env bash
#
# Ctrl+C and kill (docs/processes.md): a process a kill ends ends with status -EINTR, wherever it was, and
# never sees an error from the call it was in. The shell is never ended by it.
#
# bin/os.bin is copied and given libtest.elf (programs/libtest, the modes spin ... killres) and taptest.elf.
# Everything is read from the debug log (kernel "# exit"/"# end" lines, the shell's "# ready shell", the
# programs' notes). In one session:
#   spin       a foreground program that never calls the kernel: Ctrl+C ends it with -EINTR, the shell is ready again
#   noter      a foreground program that calls the kernel in a loop, a note each: no note comes after the kill
#              (the call that follows it ends the process at its entry); the kernel's log line about the kill
#              (key phrase "killed by") is the only mark of when the key came
#   napper     a sleep loop (60 s, far longer than the test waits) in the background, ended by "kill <pid>"
#   keyloop    a background program waiting for a key, ended by "kill 0 1x <pid>": the wait never returns to it,
#              and the pid that names nobody and the word that is no number before it don't stop the kill
#   keyfile    the same with a file open for writing, killed while another program (hog) reads a file in a loop
#              (the filesystem lock is busy much of the time): closing the written file waits for the disk on the
#              process's own kernel stack; the byte is in the image and fsck.fat is clean; the hog is not cut
#              short, and ends with -EINTR when it is killed too
#   selfkill   a program that kills itself: ends with -EINTR, the call never returns to it
#   parent     a program waiting for its child, ended by kill: -EINTR for the parent (its wait never returns an
#              error), and the child lives on as an orphan (its notes go on) until it is killed too
#   killer     a program that starts a noter in the background, kills it and notes "# killed <pid>" when the kill
#              returned: the noter ends with -EINTR, no note of it comes after that line, the killer exits 0
#   killres    kill with pid 0, -1, an unknown pid and a console's shell gives -ESRCH and -EPERM, exit 0
#   prompt     Ctrl+C at a prompt with a half-typed command drops the command and the shell goes on
# A program a kill reached while it waited or slept that saw the call return writes to address 0: a "# fault" line,
# or "not ok" from napper, fails the test. bin/os.bin must not change.
#
# Needs mtools. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=30

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

PROGRAM=programs/libtest/build/libtest.elf
TAPTEST=programs/taptest/build/taptest.elf
host_begin kill "$PROGRAM" "$TAPTEST"
IMAGE="$OUT/kill.img"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" "$PROGRAM" ::libtest.elf
mcopy -i "$IMAGE" "$TAPTEST" ::taptest.elf
code() { awk -v n="$1" '$1 == "#define" && $2 == n { print $3 }' include/rorthox/status.h; }
EINTR=$(code EINTR)
[ -n "$EINTR" ] || { echo "kill: no EINTR in include/rorthox/status.h" >&2; exit 1; }

EXITS=2 # spin and noter ended before the first exited call
LATE=0  # kills whose process did not end in time
# note_pid <mode>: the pid in the program's "# <mode> <pid>" note.
note_pid() { grep -aE "^# $1 [0-9]+\$" "$Q_LOG" | tail -n 1 | awk '{ print $3 }'; }
# exited: wait for one more process to end with -EINTR (the kernel's "# exit" line, then its "# end").
exited() {
    EXITS=$((EXITS + 1))
    wait_log "^# exit -$EINTR 0:/libtest[.]elf\$" "$RUN_TIMEOUT" "$EXITS" &&
        wait_log '^# end 0:/libtest[.]elf$' "$RUN_TIMEOUT" "$EXITS" || LATE=$((LATE + 1))
}
# shell_line <command>: type it after noting the shell's ready markers, for wait_shell.
shell_line() {
    track_program "${1%% *}"
    type_line "$1"
}
# background <mode>: start "libtest.elf <mode> &" and wait for its note and the next prompt.
background() {
    shell_line "libtest.elf $1 &"
    wait_shell "$RUN_TIMEOUT" || true
    wait_log "^# $1 [0-9]+\$" "$RUN_TIMEOUT" || true
}
# kill_mode <mode> [words]: "kill [words] <pid>" for the process of that mode, and wait for its end.
kill_mode() {
    shell_line "kill ${2:+$2 }$(note_pid "$1")"
    exited
    wait_shell "$RUN_TIMEOUT" || true
}

echo "kill: boot"
qemu_start "$IMAGE" "$OUT"
spin=none noter=none shell_after=0
if wait_shell "$BOOT_TIMEOUT"; then
    # A program in ring 3 that never calls the kernel: Ctrl+C reaches it by the key's interrupt.
    start_program "libtest.elf spin"
    wait_log '^# spin [0-9]+$' "$RUN_TIMEOUT" || true
    qemu_cmd "sendkey ctrl-c"
    end_program "$RUN_TIMEOUT" || true
    spin=${Q_STATUS:-none}
    wait_shell "$RUN_TIMEOUT" && shell_after=1 || true

    # Calls the kernel in a loop, one note each: Ctrl+C ends it before the call that follows the key.
    start_program "libtest.elf noter"
    noter_ran=0
    wait_log '^# noter 20$' "$RUN_TIMEOUT" && noter_ran=1 || true
    qemu_cmd "sendkey ctrl-c"
    end_program "$RUN_TIMEOUT" || true
    noter=${Q_STATUS:-none}
    wait_shell "$RUN_TIMEOUT" || true
    # The kernel's log line about the kill is the only mark of when it came; every note after it is a call the
    # process made. Only its key phrase is read.
    cp "$Q_RUN_LOG" "$OUT/noter.log"
    noter_kill=$(awk '!/^# / && /killed by/ { k++ } END { print k + 0 }' "$OUT/noter.log")
    noter_after=$(awk '!/^# / && /killed by/ { k = 1; next }
        k && /^# noter [0-9]+$/ { n++ } END { print n + 0 }' "$OUT/noter.log")

    # In the background: the shell has the keys, "kill <pid>" ends them. The keyloop's kill starts with a pid
    # nobody has and a word that is no number: the shell still kills the pid after them.
    background napper
    kill_mode napper
    background keyloop
    kill_mode keyloop "0 1x"

    # An open file, killed while another program keeps the filesystem lock and the disk busy
    background keyfile
    background hog
    kill_mode keyfile
    kill_mode hog

    # Kills itself.
    shell_line "libtest.elf selfkill &"
    wait_shell "$RUN_TIMEOUT" || true
    exited

    # A parent waiting for its child: only the parent ends, the child goes on.
    shell_line "libtest.elf parent &"
    wait_shell "$RUN_TIMEOUT" || true
    wait_log '^# orphan [0-9]+$' "$RUN_TIMEOUT" || true
    kill_mode parent
    orphans=$(log_count '^# orphan [0-9]+$')
    wait_log '^# orphan [0-9]+$' "$RUN_TIMEOUT" $((orphans + 3)) && orphan_lives=yes || orphan_lives=no
    kill_mode orphan-pid

    # A program kills another one and notes it as soon as the kill returned: the noter calls the kernel no more.
    start_program "libtest.elf killer"
    end_program "$RUN_TIMEOUT" 2 || true
    cp "$Q_RUN_LOG" "$OUT/killer.log"
    killer_exits=$(grep -acE "^# exit (0|-$EINTR) 0:/libtest[.]elf\$" "$OUT/killer.log" || :)
    killer_notes=$(awk '/^# noter [0-9]+$/ { n++ } END { print n + 0 }' "$OUT/killer.log")
    killer_after=$(awk '/^# killed [0-9]+$/ { k++; next } k && /^# noter [0-9]+$/ { n++ }
        END { print (k == 1 ? n + 0 : "no kill") }' "$OUT/killer.log")
    wait_shell "$RUN_TIMEOUT" || true
    # kill with pids that name no process, and with a console's shell
    run_program "libtest.elf killres" "$RUN_TIMEOUT" || true
    killres_status=${Q_STATUS:-none}
    cp "$Q_RUN_LOG" "$OUT/killres.log"
    wait_shell "$RUN_TIMEOUT" || true

    # Ctrl+C at a prompt: the half-typed command is dropped, the shell stays and runs the next one.
    track_program taptest.elf
    type_text "taptest.elf args AAA"
    qemu_cmd "sendkey ctrl-c"
    wait_shell "$RUN_TIMEOUT" && prompt_again=yes || prompt_again=no
    run_program "taptest.elf args BBB" "$RUN_TIMEOUT" || true
    prompt_status=${Q_STATUS:-none}
    cp "$Q_RUN_LOG" "$OUT/prompt.log"
fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "Ctrl+C ended the spinning program with -EINTR" test "$spin" = "-$EINTR"
check_that "the shell was ready again after it" test "$shell_after" = 1
check_that "the program that calls the kernel in a loop was running when Ctrl+C came" test "${noter_ran:-0}" = 1
check_that "Ctrl+C ended the program that calls the kernel in a loop with -EINTR" test "$noter" = "-$EINTR"
check_that "the kernel logged the kill of that program once" test "${noter_kill:-0}" = 1
check_that "that program made no call after the kill" test "${noter_after:-x}" = 0
check_that "kill ended every other program in time, each with -EINTR (the sleep loop, both key waiters, the file reader, itself, the parent, the orphan, the killer's noter)" \
    test "$LATE" = 0 -a "$(log_count "^# exit -$EINTR 0:/libtest[.]elf\$")" = 10
check_that "the orphan went on after its parent was killed" test "${orphan_lives:-no}" = yes
check_that "a program killed another (killer exit 0, noter -EINTR) after the noter made calls" \
    test "${killer_exits:-0}" = 2 -a "$(grep -ac "^# exit -$EINTR " "$OUT/killer.log" || :)" = 1 -a "${killer_notes:-0}" -gt 0
check_that "the killed noter made no call after the kill returned" test "${killer_after:-x}" = 0
check_that "the file the killed program had open was closed with its byte" test "$(mtype -i "$IMAGE" ::KILL.TXT 2> /dev/null)" = k
fsck_clean "fsck.fat: the image after the kills is clean" "$IMAGE" "$(python3 -B scripts/tests/lib/fat-random-tree.py clusters "$IMAGE")" "$OUT/fsck.log"
check_that "no program saw a call return that a kill had ended (no fault, no failed sleep)" \
    test "$(kernel_lines fault | wc -l)" = 0 -a "$(log_count '^not ok ')" = 0
check_that "killres exited with status 0" test "${killres_status:-none}" = 0
tap_check "kill: pid 0, -1, an unknown pid and a shell" "$OUT/killres.log"
check_that "Ctrl+C at a prompt: the shell asked again" test "${prompt_again:-no}" = yes
check_that "the next command ran (status 0) and the dropped one did not" \
    test "${prompt_status:-none}" = 0 -a "$(grep -ac '^# argv 2 BBB$' "$OUT/prompt.log")" = 1 -a "$(grep -ac 'AAA' "$OUT/prompt.log" || true)" = 0
check_image_unchanged
finish kill
