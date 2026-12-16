#!/usr/bin/env bash
#
# The test protocol (README "Testing"): what a test program, the shell and the kernel write to the debug
# log, and the harness that reads it. Boots a copy of bin/os.bin with programs/taptest added and runs
# taptest.elf in modes: two passed checks (plan complete, status 0), a failed check (status 1, the harness
# says so), main returning 3 (the kernel logs status 3 once, before "# end"), arguments, bad pointers to
# syscalls 26 and 27 (every one refused, nothing written), a ring-3
# page fault (exactly one "# fault", then one "# end", and the shell still starts programs), a child started
# through syscall 6 with control bytes after "//" in its path, and "blank.elf//taptest.elf" typed at the shell
# (both are named by the path the kernel read, 0:/blank.elf). Two more boots
# end QEMU through the exit device: the guest's status 0 and 1 must come back as the QEMU status.
#
# Before that, a host check (scripts/tests/host/protocol.c) of the real kernel/klog/protocol.c: every kind of
# kernel protocol line is one printable line that syscall 26 refuses, a table of refused and accepted lines, and
# a seeded fuzz of lines near the rule. The harness readers of scripts/qemu-lib.sh (kernel_lines for every kind's
# word, klog_lines, program_status, the "# end" match of track_program, debug_exit_code, the panic match) run
# over the fuzz lines: they find kernel lines among all of them and none among those the rule lets through.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (for one program)
#      FUZZ_SEED=0x5eed   FUZZ_LINES=100000

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/test-protocol
PROGRAM=programs/taptest/build/taptest.elf
host_begin test-protocol "$PROGRAM"
cp bin/os.bin "$OUT/disk.bin"
mcopy -i "$OUT/disk.bin" "$PROGRAM" ::

# lines <file> <ere>: the lines of <file> that match.
lines() { grep -aE -- "$2" "$1" || true; }

echo "test-protocol: host check of the kernel's protocol lines and the rule of syscall 26"
PROTOCOL_SOURCES=(scripts/tests/host/protocol.c kernel/klog/protocol.c kernel/arch/i686/console.c kernel/string/string.c)
host_build protocol $HOST_UBSAN -- "${PROTOCOL_SOURCES[@]}" || true
host_run protocol kinds
check "host kinds: every kernel line kind is one printable line that syscall 26 refuses" "$OUT/host-protocol-status.txt" "exit=0" line
host_cases "host kinds" checks kinds
# Every kind's word, from the lines the kernel writes ("  kind <n>: # <word> ...")
WORDS=$(sed -n 's/^  kind [0-9]*: # \([^ ]*\).*/\1/p' "$HOST_LOG" 2> /dev/null || true)
host_run protocol table
check "host table: refused and accepted lines" "$OUT/host-protocol-status.txt" "exit=0" line
host_run protocol fuzz "${FUZZ_SEED:-0x5eed}" "${FUZZ_LINES:-100000}" "$OUT/fuzz-all.txt" "$OUT/fuzz-accepted.txt"
check "host fuzz: lines written" "$OUT/host-protocol-status.txt" "exit=0" line
# The release profile's switch: the same source built with CONFIG_TEST_HOOKS 0 writes no line.
mkdir -p "$OUT/release"
printf '#include "%s"\n#undef CONFIG_TEST_HOOKS\n#define CONFIG_TEST_HOOKS 0\n' \
    "$PWD/build/config/rorthox-config.h" > "$OUT/release/rorthox-config.h"
host_check protocol-release $HOST_UBSAN -I "$OUT/release" -- "${PROTOCOL_SOURCES[@]}" -- release

# kernel_reads <file>: what each harness reader takes for a kernel line in <file>.
kernel_reads() {
    local w n=0 saved="${Q_LOG:-}"
    for w in $WORDS; do n=$((n + $(kernel_lines "$w" "$1" | wc -l))); done
    echo "kernel_lines=$n"
    echo "klog_lines=$(klog_lines "$1" | wc -l)"
    echo "program_status=$(program_status t.elf "$1" || echo none)"
    Q_LOG="$1"
    track_program t.elf
    echo "end=$(log_count "$Q_END_ERE")"
    Q_LOG="$saved"
    # Only the lines that name debug-exit, so that a later "# end" line can't hide them from the reader.
    echo "debug_exit=$(grep -a debug-exit "$1" | debug_exit_code /dev/stdin)"
    # After a "# debug-exit" line, no line of <file> may look like the guest carried on.
    echo "debug_exit_after=$( (echo '# debug-exit 3 0:/t.elf'; cat "$1") | debug_exit_code /dev/stdin)"
    # The same without the lines that name debug-exit, so that one late line can't hide the others from the count.
    echo "debug_exit_reset=$( (echo '# debug-exit 3 0:/t.elf'; grep -av debug-exit "$1") | debug_exit_code /dev/stdin)"
    echo "panic=$(grep -acF "$Q_PANIC" "$1" || true)"
}
kernel_reads "$OUT/fuzz-all.txt" > "$OUT/fuzz-all-reads.txt"
kernel_reads "$OUT/fuzz-accepted.txt" > "$OUT/fuzz-accepted-reads.txt"
sed 's/^/# all: /' "$OUT/fuzz-all-reads.txt"
check_that "fuzz: the generator found every kind's word" test "$(echo $WORDS | wc -w)" -ge 5
check_that "fuzz: the readers find kernel lines among all the lines" test \
    "$(grep -cE '^(kernel_lines|klog_lines|end|panic)=[1-9]|^(program_status=-?|debug_exit=)[0-9]|^debug_exit_reset=$' "$OUT/fuzz-all-reads.txt")" = 7
check_that "fuzz: the rule lets through lines too" test "$(wc -l < "$OUT/fuzz-accepted.txt")" -gt 1000
check_that "fuzz: no reader takes a line the rule lets through for a kernel line" test "$(cat "$OUT/fuzz-accepted-reads.txt")" = \
    "$(printf 'kernel_lines=0\nklog_lines=0\nprogram_status=none\nend=0\ndebug_exit=\ndebug_exit_after=3\ndebug_exit_reset=3\npanic=0')"

echo "test-protocol: run taptest.elf in modes"
qemu_start "$OUT/disk.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "taptest.elf pass" "$RUN_TIMEOUT" || true
    tap_check "pass: results and plan agree"
    check_that "pass: status 0" test "${Q_STATUS:-}" = 0

    run_program "taptest.elf fail" "$RUN_TIMEOUT" || true
    tap_verdict "$Q_RUN_LOG" > /dev/null && verdict=0 || verdict=$?
    check_that "fail: the harness reports the failed check" test "$verdict" = 1
    check_that "fail: one not ok, with its reason" test "$(lines "$Q_RUN_LOG" '^not ok [0-9]+ .* # .')" != ""
    check "fail: the plan still counts both checks" "$Q_RUN_LOG" "1..2" line
    check_that "fail: status 1" test "${Q_STATUS:-}" = 1

    run_program "taptest.elf status" "$RUN_TIMEOUT" || true
    tap_check "status: results and plan agree"
    check_that "status: main's return value 3 is the exit status" test "${Q_STATUS:-}" = 3
    check_that "status: one \"# exit\" line for the run, before its \"# end\"" test \
        "$(lines "$Q_RUN_LOG" '^# (exit|end) ' | sed -E 's/ [^ ]*taptest[.]elf$//' | tr '\n' '|')" = "# exit 3|# end|"

    run_program "taptest.elf args a b" "$RUN_TIMEOUT" || true
    check_that "args: every argument, in order" test \
        "$(lines "$Q_RUN_LOG" '^# argv ' | tr '\n' '|')" = "# argv 0 taptest.elf|# argv 1 args|# argv 2 a|# argv 3 b|"
    tap_check "args: results and plan agree"

    run_program "taptest.elf badptr" "$RUN_TIMEOUT" || true
    tap_check "badptr: every bad pointer, line and code refused"
    check_that "badptr: refused lines never reach the log" test "$(log_count leak)" = 0
    check_that "badptr: a 255-character line arrives whole" test "$(log_count '^b{255}$')" = 1
    check_that "badptr: lines that only start like kernel lines arrive" test \
        "$(log_count ' kept$')/$(log_count '^# ready taptest$')/$(log_count '^# end$')" = 4/1/0
    check_that "badptr: status 0" test "${Q_STATUS:-}" = 0

    run_program "taptest.elf fault" "$RUN_TIMEOUT" || true
    check_that "fault: one \"# fault 14\" line, then one \"# end\" line" test \
        "$(lines "$Q_RUN_LOG" '^# (fault|end) ' | sed -E 's/ [^ ]*taptest[.]elf$//' | tr '\n' '|')" = "# fault 14|# end|"
    check_that "fault: no exit status" test -z "${Q_STATUS:-}"
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    check_that "fault: the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0

    # The child's path holds a newline, 0x01 and ESC after "//": the kernel names the child by the path it read.
    ends=$(log_count '^# end 0:/blank[.]elf$')
    run_program "taptest.elf badname" "$RUN_TIMEOUT" || true
    tap_check "badname: results and plan agree"
    wait_log '^# end 0:/blank[.]elf$' "$RUN_TIMEOUT" $((ends + 1)) || true
    run_log
    check_that "badname: the child's \"# exit\" and \"# end\" name 0:/blank.elf" test \
        "$(lines "$Q_RUN_LOG" '^# (exit|end) .*blank' | tr '\n' '|')" = "# exit 0 0:/blank.elf|# end 0:/blank.elf|"
    check_that "badname: nothing after \"//\" reaches the log" test "$(log_count forged)" = 0

    # Typed at the shell: the program after "//" is not the one that ran, and gets no status.
    track_program blank.elf
    type_line "blank.elf//taptest.elf"
    end_program "$RUN_TIMEOUT" || true
    check_that "blank.elf//taptest.elf: blank.elf ran, status 0" test "${Q_STATUS:-}" = 0
    check_that "blank.elf//taptest.elf: no status for taptest.elf" test \
        "$(program_status taptest.elf "$Q_RUN_LOG" || echo none)" = none
fi
qemu_stop || true
check_that "the shell wrote its ready marker" test "$(log_count '^# ready shell$')" -ge 1
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

# The guest ends QEMU with its own result: the status comes back as QEMU's exit status.
for code in 0 1; do
    echo "test-protocol: taptest.elf exit $code ends QEMU"
    qemu_start "$OUT/disk.bin" "$OUT/exit$code"
    if wait_shell "$BOOT_TIMEOUT"; then
        type_line "taptest.elf exit $code"
        qemu_wait_exit "$RUN_TIMEOUT" || true
    fi
    check_that "exit $code: QEMU ends with guest status $code" test "${Q_GUEST_STATUS:-}" = "$code"
    qemu_kill   # a start that failed must not keep the disk locked
done
finish test-protocol
