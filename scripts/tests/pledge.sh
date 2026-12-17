#!/usr/bin/env bash
#
# The per-program syscall filter (syscall 30, kernel/isr80h/pledge.c). Boots a copy of bin/os.bin with
# programs/pledgetest added as pledge.elf (program lookup needs an 8.3 name) and runs it in modes:
#   <category>  for each of the 8 categories the program gives up that one, writes "ok 1", and makes one
#               call of it. The kernel ends it at that call: "# pledge <nr> <path>" then "# end <path>",
#               no "# exit" and no "ok 2". Before that call it asks for the whole set back and must get
#               -EPERM (its "ok 1" says so): a refused widening that was stored anyway would let the call
#               through. The refused call has no effect: the WRITE open created no
#               file, the mkdir no directory, the proc call started no blank.elf.
#   cpathopen   holding wpath but not cpath, an APPEND open (13) or a WRITE open of a long name (25)
#   cpathlong   ends the program the same way and creates no file.
#   allowed     what syscall 30 answers (the program's own results and plan), then pledge(0) and
#               exit(3): exit always works.
#   inherit     a program without rpath starts "pledge.elf open", which doesn't pledge: the child is
#               ended at its open, the parent still exits with 0.
# The release build keeps the filter: release-profile.sh sees syscall 30 answer -EINVARG, not -ENOSYS.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for one program)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/pledgetest/build/pledgetest.elf
host_begin pledge "$PROGRAM"
cp bin/os.bin "$OUT/disk.bin"
mcopy -i "$OUT/disk.bin" "$PROGRAM" ::pledge.elf

# nr <NAME>: the number of syscall SYSCALL_<NAME>, from the syscall header.
nr() { awk -v name="SYSCALL_$1" '$1 == "#define" && $2 == name { print $3 }' build/config/rorthox-syscalls.h; }
# order: the kernel's pledge, exit and end lines of the run without their path, joined with "|".
order() { kernel_lines '(pledge|exit|end)' "$Q_RUN_LOG" | sed -E 's| [^ ]*/pledge[.]elf$||' | tr '\n' '|'; }
# results <n>: how many "ok <n> " lines the run has.
results() { grep -acE "^ok $1 " "$Q_RUN_LOG" || true; }
# on_image <path>: mtools finds <path> on the test image.
on_image() { mdir -i "$OUT/disk.bin" "::$1" > /dev/null 2>&1; }

qemu_start "$OUT/disk.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    for pair in stdio:GET_TICKS rpath:FILE_OPEN wpath:FILE_OPEN cpath:MKDIR proc:INVOKE_SYSTEM_COMMAND \
            tty:TERMINAL_MOVE_CURSOR klog:KLOG_READ debug:DEBUG_WRITE cpathopen:FILE_OPEN cpathlong:OPEN_LONG; do
        mode=${pair%%:*} call=${pair#*:}
        run_program "pledge.elf $mode" "$RUN_TIMEOUT" || true
        check_that "$mode: ended at its $call (a pledge line for syscall $(nr "$call"), then its end, no exit status)" \
            test "$(order)" = "# pledge $(nr "$call")|# end|"
        check_that "$mode: it got to the call (ok 1) and no further (no ok 2)" \
            test "$(results 1)/$(results 2)" = 1/0
    done
    check_that "every refusal is a warning in the kernel log" \
        test "$(klog_lines "$Q_LOG" | grep -cE '^W \[[0-9]+\] pledge: ' || true)" = 10

    run_program "pledge.elf allowed" "$RUN_TIMEOUT" || true
    tap_check "allowed: results and plan agree"
    check_that "allowed: after pledge(0), exit still works (status 3)" test "${Q_STATUS:-}" = 3
    check_that "allowed: the program was not ended by the filter" test "$(order)" = "# exit 3|# end|"

    # Parent and child are both pledge.elf: wait for both ends.
    track_program pledge.elf
    type_line "pledge.elf inherit"
    end_program "$RUN_TIMEOUT" 2 || true
    check_that "inherit: the child, which never pledged, was ended at its open" \
        test "$(kernel_lines pledge "$Q_RUN_LOG" | sed -E 's| [^ ]*$||')" = "# pledge $(nr FILE_OPEN)"
    check_that "inherit: the child's open never returned (the parent's ok 1 is the only one)" \
        test "$(results 1)" = 1
    check_that "inherit: the parent exits with 0" test "${Q_STATUS:-}" = 0
    tap_check "inherit: the parent's results and plan agree"

    # Every program so far has ended: a blank.elf the proc case started would have ended too.
    check_that "proc: the refused call started no blank.elf" test -z "$(kernel_lines end | grep blank || true)"
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    check_that "a program that never pledges runs as before (status 0)" test "${Q_STATUS:-}" = 0
else
    check_failed "the shell became ready"
fi
qemu_stop || true
check "no kernel panic" "$Q_LOG" "$Q_PANIC" absent
check_that "the image holds the program (the next check can see files)" on_image pledge.elf
check_that "the refused WRITE and APPEND opens made no file and the refused mkdir no directory" \
    test "$(on_image PLW.TXT && echo file)$(on_image pledge-long-name.txt && echo long)$(on_image PLDIR && echo dir)" = ""
check_image_unchanged
finish pledge
