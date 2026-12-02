#!/usr/bin/env bash
#
# Ticks (syscall 19): rorthox_get_ticks() returns the kernel's delivered timer ticks, takes no
# operands and never reads the user stack.
#
# 1. Host check (scripts/tests/host/clock.c, ASan + UBSan): the real handler returns
#    pit_get_ticks() unchanged for 0, 1, 0x7fffffff, 0x80000000, 0xfffffffe and 0xffffffff,
#    reads the clock once, and makes no task lookup, no stack read and no frame access.
# 2. The stdlib wrapper in libtest.elf is exactly push %ebp; mov %esp,%ebp; mov $SYSCALL_GET_TICKS,%eax;
#    int $0x80; pop %ebp; ret: eax is set right before the int and returned as the int left it
#    (a high-bit value is not an error). Anything else, or a wrapper objdump can't read, fails.
# 3. QEMU: copy bin/os.bin, add programs/libtest to the copy only, and run "libtest.elf clock":
#    three sleep(50) take 7..100 ticks each by the new clock, a busy loop sees the value go up
#    5 times (by 1..100 each), int 0x80 with a garbage esp (0, 0xdeadbeef, 0xfffffffc,
#    0x3ff001), repeated for at least 30 ticks so timer IRQs also arrive while esp is garbage,
#    returns a value between the calls before and after it and gets its esp back,
#    and the wrapper keeps ebx, esi, edi, ebp, esp and the stack word above its arguments.
#    The garbage esp loop's round limit scales with the busy loop's calls (no fixed speed
#    bound); the program writes both counts and the limit as notes. It reports every result on the
#    debug log (tap.h): the results and the plan must agree, and it must end with status 0.
#    The shell then still runs blank.elf. bin/os.bin itself must not change.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60   STEP_TIMEOUT=90

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-90}"
HOST_CC="${HOST_CC:-cc}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/clock
PROGRAM=programs/libtest/build/libtest.elf
mkdir -p "$OUT"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.bin
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] && [ -f build/config/rorthox-config.h ] ||
    { echo "clock: run 'make all' first" >&2; exit 1; }

echo "clock: host check of the syscall handler (AddressSanitizer, UndefinedBehaviorSanitizer)"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w -fsanitize=address,undefined \
        -fno-sanitize-recover=all -fno-omit-frame-pointer \
        -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
        -I kernel -I build/config -I scripts/tests/host \
        scripts/tests/host/clock.c -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if ASAN_OPTIONS=detect_leaks=0 "$OUT/host-check" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log" | head -n 20
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0" "$OUT/host-status.txt" "exit=0" line
check "no sanitizer report"                       "$OUT/host-check.log" "runtime error" absent
check "no AddressSanitizer report"                "$OUT/host-check.log" "AddressSanitizer" absent
check "host check: every handler case passed"     "$OUT/host-check.log" "clock host check: 0 of 6 cases failed" line

echo "clock: the stdlib wrapper"
number=$(awk '$1 == "#define" && $2 == "SYSCALL_GET_TICKS" { print $3 }' build/config/rorthox-config.h)
vector=$(awk '$1 == "#define" && $2 == "RORTHOX_SYSCALL_VECTOR" { print $3 }' build/config/rorthox-config.h)
# The stdlib's wrappers are in the .asm section, which -d skips.
i686-elf-objdump -D --no-show-raw-insn "$PROGRAM" |
    awk '/^[0-9a-f]+ <rorthox_get_ticks>:/ { on = 1; next } on && /^$/ { on = 0 }
         on { sub(/^ *[0-9a-f]+:\t/, ""); sub(/[ \t]+$/, ""); print }' \
    > "$OUT/wrapper.txt"
sed 's/^/  /' "$OUT/wrapper.txt"
# The only accepted wrapper: these six instructions, nothing before, between or after them.
printf '%s\n' 'push   %ebp' 'mov    %esp,%ebp' "$(printf 'mov    $0x%x,%%eax' $((number)))" \
    "$(printf 'int    $0x%x' $((vector)))" 'pop    %ebp' 'ret' > "$OUT/wrapper-expected.txt"
awk -v int_line="$(printf 'int    $0x%x' $((vector)))" \
    -v mov_line="$(printf 'mov    $0x%x,%%eax' $((number)))" \
    '$0 == int_line { if (prev == mov_line) print "number"; exit } { prev = $0 }' \
    "$OUT/wrapper.txt" > "$OUT/wrapper-check.txt"
if [ -n "$number" ] && [ -n "$vector" ] && cmp -s "$OUT/wrapper.txt" "$OUT/wrapper-expected.txt"; then
    echo "exact" >> "$OUT/wrapper-check.txt"
fi
check "wrapper: eax = SYSCALL_GET_TICKS ($number) right before the int" "$OUT/wrapper-check.txt" "number" line
check "wrapper: exactly the six expected instructions"      "$OUT/wrapper-check.txt" "exact" line

hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
cp bin/os.bin "$OUT/clock.bin"
mcopy -i "$OUT/clock.bin" "$PROGRAM" ::libtest.elf

echo "clock: run libtest.elf clock"
qemu_start "$OUT/clock.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "libtest.elf clock" "$STEP_TIMEOUT" || true
    status="${Q_STATUS:-}"
    tap_check "clock: sleeps, ticks, garbage esp and registers, as expected"
    # How close the loops came to their limits on this accelerator, for the log.
    grep -E '^# (garbage esp|busy loop)' "$Q_RUN_LOG" | sed 's/^/  /' || true
    run_program "blank.elf" "$STEP_TIMEOUT" || true
fi
qemu_stop || true
[ "$hash_before" = "$(sha256sum bin/os.bin | cut -d' ' -f1)" ] && echo "unchanged" > "$OUT/image.txt" ||
    echo "changed" > "$OUT/image.txt"

check "no kernel panic (debug log)"                       "$Q_LOG" "$Q_PANIC" absent
check_that "libtest ended with status 0"                  test "${status:-}" = 0
check_that "blank.elf started from the shell afterwards"  test "${Q_STATUS:-}" = 0
check "bin/os.bin not changed by the test"                "$OUT/image.txt" "unchanged" line
finish clock
