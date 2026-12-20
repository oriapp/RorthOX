#!/usr/bin/env bash
#
# The release build has no test hooks: the test-only syscalls 26 and 27 are not there (nor is the tracer's
# syscall 29 or any of its symbols; nor is syscall 31, the stack protector's fault hook), and nothing
# reaches the debug port (0xE9) or the exit device (0xF4). The syscall filter (30) stays: both images answer
# it. programs/profprobe replaces shell.elf in (only console 1's copy probes; the copies the kernel starts on
# the other consoles end at once)
# a copy of the release image and calls 26 and 27 with raw "int 0x80" (the release library has no
# stubs for them), with arguments a real handler refuses (an unowned pointer, the code 200), and a
# number that nothing implements. That unused number gives -ENOSYS on both images, and release must
# answer 26 and 27 exactly like it; the same probe on a test image gets another answer. The probe reports through 0:/RESULT.TXT, because
# the debug log is off in release. Its last act is a valid syscall 27: the test image ends QEMU
# there. When the release probe ends, the kernel panics and halts: QEMU must still be
# running then (the exit device did not end it) and the debug log file must be empty. The panic line,
# a production diagnostic, must still reach the serial port, and nothing else of the test protocol.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/halt-state.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/release-profile
RELEASE=out/release
PROBE=programs/profprobe/build/profprobe.elf
# -ENOSYS is part of the syscall ABI, so the value is fixed here
enosys=-15
einvarg=-2
for f in "$RELEASE/bin/os.bin" "$RELEASE/build/kernelfull.o" "$RELEASE/programs/stdlib/stdlib.elf" \
         build/kernelfull.o programs/stdlib/stdlib.elf bin/os.bin "$PROBE"; do
    [ -f "$f" ] || { echo "release-profile: $f not found, run 'make all' and 'make PROFILE=release all' first" >&2; exit 1; }
done
rm -rf "$OUT"
mkdir -p "$OUT"

# probe_image <image> <copy>: <copy> boots the probe instead of the shell.
probe_image() {
    cp "$1" "$2"
    mattrib -i "$2" -r ::shell.elf
    mdel -i "$2" ::shell.elf
    mcopy -i "$2" "$PROBE" ::shell.elf
}

# wait_result <image> <seconds>: until the probe's 0:/RESULT.TXT is complete (its last word is "end").
wait_result() {
    local deadline=$((SECONDS + $2))
    while ((SECONDS < deadline)); do
        mtype -i "$1" ::RESULT.TXT 2> /dev/null | grep -qE ' end$' && return 0
        qemu_running || return 1
        sleep 0.5
    done
    return 1
}

# result <image> <name>: the number the probe stored under <name> (empty if there is none).
result() {
    mtype -i "$1" ::RESULT.TXT 2> /dev/null | tr ' ' '\n' | sed -n "s/^$2=\(-\{0,1\}[0-9][0-9]*\)\$/\1/p" | head -1 || true
}

same() { [ -n "$1" ] && [ "$1" = "$2" ]; }
differs() { [ -n "$1" ] && [ -n "$2" ] && [ "$1" != "$2" ]; }
negative() { [ -n "$1" ] && [ "$1" -lt 0 ]; }

# The symbols a build has for the test-only calls (the rows whose option release leaves off):
# kernel handlers and entries, user stubs.
debug_symbols() {
    local names
    names=$(awk 'FNR == NR { if ($2 == ":=" && $3 == "n") off[$1] = 1; next }
        $1 ~ /^[0-9]+$/ && ("CONFIG_" $3) in off { printf "%s(sys_%s|syscall_entry_%s|%s)", sep, $2, $2, $5; sep="|" }
        END { printf "%sdebug_fault_stack_smash", sep }' \
        "$RELEASE/build/config/auto.conf" include/rorthox/syscalls.tbl)
    i686-elf-nm "$@" | awk '{ print $NF }' | grep -E "^($names)$" || true
}
# The tracer's symbols (kernel/isr80h/trace.c and the boot word's name).
tracer_symbols() {
    i686-elf-nm "$1" | awk '{ print $NF }' | grep -E '^(trace_[a-z_]+|boot_args_strace)$' || true
}

echo "release-profile: probe on the release image"
probe_image "$RELEASE/bin/os.bin" "$OUT/release.bin"
Q_SERIAL="file:$OUT/release/serial.log"   # production diagnostics: the panic goes to the serial port
qemu_start "$OUT/release.bin" "$OUT/release"
wait_result "$OUT/release.bin" 120 || true
# The probe ends, no task is left and the kernel panics: the CPU halts with interrupts off.
wait_halted "$OUT/release/halt.txt" 240
running=0
if qemu_running; then running=1; fi
qemu_stop || true
unused=$(result "$OUT/release.bin" unused)
r_write_bad=$(result "$OUT/release.bin" write_bad)
r_write_ok=$(result "$OUT/release.bin" write_ok)
r_exit_bad=$(result "$OUT/release.bin" exit_bad)
r_trace=$(result "$OUT/release.bin" trace)
r_pledge=$(result "$OUT/release.bin" pledge)
r_fault=$(result "$OUT/release.bin" fault)

Q_SERIAL=none
echo "release-profile: the same probe on the test image"
probe_image bin/os.bin "$OUT/test.bin"
qemu_start "$OUT/test.bin" "$OUT/test"
wait_result "$OUT/test.bin" 120 || true
qemu_wait_exit 60 || true   # the probe's valid 27 ends QEMU
t_unused=$(result "$OUT/test.bin" unused)
t_write_bad=$(result "$OUT/test.bin" write_bad)
t_write_ok=$(result "$OUT/test.bin" write_ok)
t_exit_bad=$(result "$OUT/test.bin" exit_bad)
t_trace=$(result "$OUT/test.bin" trace)
t_pledge=$(result "$OUT/test.bin" pledge)
t_fault=$(result "$OUT/test.bin" fault)

debug_symbols "$RELEASE/build/kernelfull.o" "$RELEASE/programs/stdlib/stdlib.elf" > "$OUT/release-symbols.txt"
debug_symbols build/kernelfull.o programs/stdlib/stdlib.elf > "$OUT/test-symbols.txt"
tracer_symbols "$RELEASE/build/kernelfull.o" > "$OUT/release-tracer.txt"
tracer_symbols build/kernelfull.o > "$OUT/test-tracer.txt"

check_that "release: the probe ran and reported" test -n "$unused"
check_that "release: an unused syscall number gives -ENOSYS" same "$unused" "$enosys"
check_that "release: syscall 26 with an unowned pointer is answered like an unused number" same "$r_write_bad" "$unused"
check_that "release: syscall 26 with a valid line is answered like an unused number" same "$r_write_ok" "$unused"
check_that "release: syscall 27 with code 200 is answered like an unused number" same "$r_exit_bad" "$unused"
check_that "release: syscall 29 (trace) is answered like an unused number" same "$r_trace" "$unused"
check_that "release: syscall 31 (debug_fault) with a refused kind is answered like an unused number" same "$r_fault" "$unused"
check_that "release: syscall 30 (pledge) is there: an unknown bit gives -EINVARG" same "$r_pledge" "$einvarg"
check_that "release: nothing was written to the debug port" test -f "$OUT/release/debugcon.log" -a ! -s "$OUT/release/debugcon.log"
check "release: the panic line is on the serial port" "$OUT/release/serial.log" "$Q_PANIC"
check_that "release: the serial port carries no test protocol lines" test -z "$(protocol_lines "$OUT/release/serial.log")"
klog_lines "$OUT/release/serial.log" > "$OUT/release/serial.klog"
check_that "release: the kernel's boot line (info level, subsystem kernel) is on the serial port" grep -qE '^I \[[0-9]+\] kernel: ' "$OUT/release/serial.klog"
check_that "release: QEMU still ran when the kernel halted (the exit device did not end it)" test "$running" = 1
check "release: the kernel halted" "$OUT/release/halt.txt" "halted" line
check "release: the kernel halted with interrupts off" "$OUT/release/halt.txt" "interrupts off" line
check_that "release: the kernel and the library have no code for the two calls" test ! -s "$OUT/release-symbols.txt"
check_that "release: the kernel has no tracer symbol" test ! -s "$OUT/release-tracer.txt"
check_that "test image: an unused syscall number gives -ENOSYS" same "$t_unused" "$enosys"
check_that "test image: syscall 26 with an unowned pointer is refused" negative "$t_write_bad"
check_that "test image: syscall 26 with an unowned pointer is not answered like an unused number" differs "$t_write_bad" "$t_unused"
check_that "test image: syscall 27 with code 200 is refused, not answered like an unused number" differs "$t_exit_bad" "$t_unused"
check_that "test image: syscall 26 with a valid line returns 0 and the line is in the debug log" \
    test "$t_write_ok" = 0 -a "$(grep -acxF 'profprobe line' "$OUT/test/debugcon.log")" = 1
check_that "test image: syscall 27 with a valid code ends QEMU through the exit device with that status" test "$Q_GUEST_STATUS" = 3
check_that "test image: syscall 29 with a valid name returns 0" test "$t_trace" = 0
check_that "test image: syscall 31 with a refused kind gives -EINVARG" same "$t_fault" "$einvarg"
check_that "test image: syscall 30 with an unknown bit gives -EINVARG" same "$t_pledge" "$einvarg"
check_that "test image: the symbol check sees the calls (it is not empty by accident)" test -s "$OUT/test-symbols.txt"
check_that "test image: the symbol check sees the stack smash helper" grep -qx debug_fault_stack_smash "$OUT/test-symbols.txt"
check_that "test image: the tracer symbol check sees the tracer" test -s "$OUT/test-tracer.txt"
finish release-profile
