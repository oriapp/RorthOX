#!/usr/bin/env bash
#
# The syscall tracer (kernel/isr80h/trace.c): a traced program's syscalls are logged to the kernel
# log as "<name>(arguments)" before and "<name> = <result>" after the call, with the data a call
# read or wrote. Host check first (scripts/tests/host/syscall-trace.c: the decoder over a fake
# user memory), then two boots of a copy of bin/os.bin with programs/trctest and programs/trcset.
# trctest makes a few calls (a missing file, a file written and read back, a pointer nobody owns,
# trace given a pointer nobody owns (-EFAULT) and a 32 character name (-EINVARG), get_ticks) and
# exits with 0 when every call gave what it should. What is read here is the call
# name, the result name (ENOENT), the bytes shown for a write and a read, and "<bad>".
#   word   Multiboot boot with the boot word strace=trctest.elf: trctest's calls are logged, its
#          exit status is still 0 (tracing changes no result), all lines are of one process, and
#          blank.elf run afterwards adds no line.
#   shell  boot sector boot, no boot word: trctest logs nothing; "strace.elf blank.elf" traces
#          blank, and a plain blank.elf after it isn't traced; trcset.elf asks for trctest.elf to
#          be traced (syscall 29) and ends, and trctest.elf started from the shell afterwards isn't
#          traced: the request belongs to the program that made it. A 40 character name is refused.
#          "strace.elf dmesg.elf" ends: a traced log reader reads its own lines, and only the
#          tracer's line limit lets it reach the end.
# The tracer is not in the release build: release-profile.sh sees syscall 29 answered with -ENOSYS.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for each program)   HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

TRCTEST=programs/trctest/build/trctest.elf
TRCSET=programs/trcset/build/trcset.elf
host_begin syscall-trace "$TRCTEST" "$TRCSET" bin/kernel.bin
host_check syscall-trace $HOST_UBSAN -- scripts/tests/host/syscall-trace.c kernel/isr80h/trace.c kernel/string/string.c kernel/klog/errname.c
host_cases "syscall-trace" checks string escape out bad unknown width start budget
[ "${HOST_ONLY:-0}" = 0 ] || { host_end; exit 0; }

# image <name>: a copy of the image with the two test programs.
image() {
    cp bin/os.bin "$OUT/$1.bin"
    mcopy -i "$OUT/$1.bin" "$TRCTEST" "$TRCSET" ::
}
# trace_lines: the trace lines of the log so far, without the time and the subsystem.
trace_lines() { klog_lines "$Q_LOG" | sed -n 's/^[EWID] \[[0-9]*\] trace: //p'; }
trace_count() { trace_lines | wc -l; }
# has <ere>: a trace line matches.
has() { trace_lines | grep -qE -- "$1"; }
lacks() { ! has "$1"; }
# run <command>: run a program of the shell; Q_STATUS is its exit status.
run() { run_program "$1" "$RUN_TIMEOUT" || true; }

echo "syscall-trace: boot word strace=trctest.elf"
image word
Q_KERNEL=bin/kernel.bin Q_APPEND="strace=trctest.elf"
qemu_start "$OUT/word.bin" "$OUT/word"
if wait_shell "$BOOT_TIMEOUT"; then
    run "trctest.elf"
    check_that "word: trctest's calls all gave what they should (status 0)" test "$Q_STATUS" = 0
    check_that "word: the missing open is logged with its path" has '^pid [0-9]+ > file_open\("0:/MISSING.TXT", '
    check_that "word: its result names ENOENT" has '^pid [0-9]+ < file_open = -[0-9]+ ENOENT$'
    check_that "word: the write shows the bytes it is given, escaped" \
        has '^pid [0-9]+ > file_write\([0-9]+, "hello \\"trace\\"\\n", 14\)$'
    check_that "word: the read shows the bytes it wrote after the call" \
        has '^pid [0-9]+ < file_read = 14 arg2="hello \\"trace\\"\\n"$'
    check_that "word: a pointer nobody owns shows as bad" has '^pid [0-9]+ > file_open\(0x0*10 <bad>, '
    check_that "word: and the call is refused (EFAULT)" has '^pid [0-9]+ < file_open = -[0-9]+ EFAULT$'
    check_that "word: get_ticks returns a number" has '^pid [0-9]+ < get_ticks = [0-9]+$'
    check_that "word: exit never returns, so it has an enter line and no exit line" \
        test "$(trace_lines | grep -c ' > exit(')" = 1 -a "$(trace_lines | grep -c ' < exit')" = 0
    check_that "word: every line is of one process" test "$(trace_lines | awk '{ print $2 }' | sort -u | wc -l)" = 1
    before=$(trace_count)
    run "blank.elf"
    check_that "word: blank.elf runs (status 0) and adds no line" test "$Q_STATUS" = 0 -a "$(trace_count)" = "$before"
else
    check_failed "word: the shell became ready"
fi
qemu_stop || true
check "word: no kernel panic" "$Q_LOG" "$Q_PANIC" absent

echo "syscall-trace: strace.elf, and a request that belongs to its program"
image shell
unset Q_KERNEL Q_APPEND
qemu_start "$OUT/shell.bin" "$OUT/shell"
if wait_shell "$BOOT_TIMEOUT"; then
    run "trctest.elf"
    check_that "shell: trctest runs untraced (status 0)" test "$Q_STATUS" = 0
    check_that "shell: and logs nothing" test "$(trace_count)" = 0

    # strace.elf starts blank.elf through syscall 7; blank's "# end" line ends the wait.
    track_program blank.elf
    type_line "strace.elf blank.elf"
    end_program "$RUN_TIMEOUT" || true
    check_that "strace.elf blank.elf: blank ran (status 0)" test "$Q_STATUS" = 0
    # Only blank is traced, not strace.elf (whose own call would be a "> trace(" line).
    check_that "strace.elf blank.elf: blank's calls are logged, all of one process" \
        test "$(trace_count)" -gt 0 -a "$(trace_lines | awk '{ print $2 }' | sort -u | wc -l)" = 1
    check_that "strace.elf blank.elf: strace.elf itself isn't traced" lacks '^pid [0-9]+ > trace\('
    before=$(trace_count)
    check_that "strace.elf blank.elf: blank's exit has an enter line" has '^pid [0-9]+ > exit\('
    wait_shell "$BOOT_TIMEOUT" || check_failed "shell: ready again"
    run "blank.elf"
    check_that "a plain blank.elf afterwards runs (status 0) and is not traced" \
        test "$Q_STATUS" = 0 -a "$(trace_count)" = "$before"

    run "trcset.elf trctest.elf"
    check_that "trcset.elf trctest.elf: syscall 29 answers 0" test "$Q_STATUS" = 0
    run "trctest.elf"
    check_that "trctest.elf afterwards runs (status 0)" test "$Q_STATUS" = 0
    check_that "trctest.elf afterwards isn't traced: trcset's request was its own" test "$(trace_count)" = "$before"
    run "trcset.elf aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    check_that "trcset.elf with a 40 character name: syscall 29 refuses it" test "${Q_STATUS:-0}" -lt 0

    track_program dmesg.elf
    type_line "strace.elf dmesg.elf"
    # every call of the traced reader adds trace lines it reads next: slow on a loaded machine
    end_program "$((RUN_TIMEOUT * 4))" || true
    check_that "strace.elf dmesg.elf: dmesg reaches the end of the log (status 0)" test "${Q_STATUS:-}" = 0
else
    check_failed "shell: the shell became ready"
fi
qemu_stop || true
check "shell: no kernel panic" "$Q_LOG" "$Q_PANIC" absent
check_image_unchanged
finish syscall-trace
