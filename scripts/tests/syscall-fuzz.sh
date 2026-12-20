#!/usr/bin/env bash
#
# Syscall fuzzing in the guest: programs/sysfuzz makes random system calls built from the types in
# rorthox-syscall-types.h (strings at and past their limits, buffers of every awkward length, pointers at the
# kernel image, the heap table, unmapped memory and across page ends, numbers at and past their ranges) and
# ends with "ok 1 survived" if the kernel is still there. The calls are a function of the seed, so a red
# run is reproduced by its seed ("# seed <n>" in the log): `sysfuzz.elf <seed> <calls> v` also logs every call.
#
# A copy of bin/os.bin with sysfuzz.elf in it (the shipped programs stay as they are: read-only). One boot, one
# run per seed. Each run must end with status 0 and no check of its own failing; no run may panic or take a
# CPU fault (`# fault`); then the shell still starts blank.elf, blank.elf is unchanged on the disk (the
# fuzzer can create, rename and delete files, but not the shipped ones) and fsck.fat finds nothing on the copy.
#
# Env: SYSFUZZ_SEED="1 2 3 4 530845923" (the seeds, separated by spaces)   SYSFUZZ_CALLS=2000 (calls per seed)
#      BOOT_TIMEOUT=60   RUN_TIMEOUT=120+CALLS/20 (seconds for one run, and the time QEMU gets: all runs together)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
CALLS="${SYSFUZZ_CALLS:-2000}"
# 530845923 makes a file named "a" and, before the launch strings stayed off such names, started it as a program.
SEEDS="${SYSFUZZ_SEED:-1 2 3 4 530845923}"
# 50 ms a call (about 2.6 ms under TCG): a long run gets the time it needs; the nightly passes a shorter RUN_TIMEOUT so
# that a hang fails the check, with the seed in the log, before the job is cancelled.
RUN_TIMEOUT="${RUN_TIMEOUT:-$((120 + CALLS / 20))}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-$((RUN_TIMEOUT * $(echo $SEEDS | wc -w) + BOOT_TIMEOUT + RUN_TIMEOUT))}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/syscall-fuzz
PROGRAM=programs/sysfuzz/build/sysfuzz.elf
for f in bin/os.bin "$PROGRAM"; do
    [ -f "$f" ] || { echo "syscall-fuzz: $f not found, run 'make all' first" >&2; exit 1; }
done
rm -rf "$OUT"
mkdir -p "$OUT"
cp bin/os.bin "$OUT/disk.bin"
mcopy -i "$OUT/disk.bin" "$PROGRAM" ::sysfuzz.elf
mcopy -i "$OUT/disk.bin" ::blank.elf "$OUT/blank-before.elf"

# Syscalls 6 and 7 start blank.elf, and it may still run when the fuzzer has ended (the shell is ready at once): the next
# command is typed when every process but the shells (one per console) is gone, or a key goes to one of them. A process
# counts from its "start" log line to its "# end" line; the shells never end.
CONSOLES=$(kernel_config RORTHOX_CONSOLES) || { echo "syscall-fuzz: no RORTHOX_CONSOLES" >&2; exit 1; }
wait_children_gone() {
    local deadline=$((SECONDS + $1))
    while [ $(($(log_count '^I \[[0-9]+\] proc: pid [0-9]+ start ') - $(log_count '^# end '))) -gt "$CONSOLES" ]; do
        qemu_running && [ "$SECONDS" -lt "$deadline" ] || return 1
        sleep 0.2
    done
}

echo "syscall-fuzz: seeds $SEEDS, $CALLS calls each"
qemu_start "$OUT/disk.bin" "$OUT"
alive=1
wait_shell "$BOOT_TIMEOUT" || { check_failed "the shell started"; alive=0; }
for seed in $SEEDS; do
    [ $alive = 1 ] || break
    if ! run_program "sysfuzz.elf $seed $CALLS" "$RUN_TIMEOUT"; then
        check_failed "seed $seed: the program ended"
        alive=0
        break
    fi
    check_that "seed $seed: logged its seed" grep -qxF "# seed $seed" "$Q_RUN_LOG"
    tap_check "seed $seed: survived (its own result and plan)"
    check_that "seed $seed: exit status 0" test "${Q_STATUS:-}" = 0
    wait_shell "$BOOT_TIMEOUT" || { check_failed "seed $seed: the shell is back"; alive=0; }
    wait_children_gone "$BOOT_TIMEOUT" || { check_failed "seed $seed: the programs it started ended"; alive=0; }
done

if [ $alive = 1 ]; then
    run_program "blank.elf" "$RUN_TIMEOUT" || true
    check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0
fi
qemu_stop || true

check "no kernel panic" "$Q_LOG" "$Q_PANIC" absent
check_that "no CPU fault ended a process" test "$(kernel_lines fault | wc -l)" = 0
# The cluster count the layout has (from the BPB): fsck_clean also checks that the summary line names it.
clusters=$(python3 -c 'import struct,sys
d = open(sys.argv[1], "rb").read(64)
bps, spc, rsvd, nfats, rootent, tot16, _, fatsz = struct.unpack_from("<HBHBHHBH", d, 11)
tot = tot16 or struct.unpack_from("<I", d, 32)[0]
print((tot - rsvd - nfats * fatsz - (rootent * 32 + bps - 1) // bps) // spc)' "$OUT/disk.bin")
fsck_clean "fsck.fat finds the disk copy sound" "$OUT/disk.bin" "$clusters" "$OUT/fsck.log"
mcopy -i "$OUT/disk.bin" ::blank.elf "$OUT/blank-after.elf"
check_that "blank.elf is unchanged on the disk" cmp "$OUT/blank-before.elf" "$OUT/blank-after.elf"
finish syscall-fuzz
