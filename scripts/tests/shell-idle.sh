#!/usr/bin/env bash
#
# The shell waits for keys in syscall 33 (rorthox_getkeyblock), so the CPU halts at its prompt.
#
# After the shell's "# ready shell" (it waits for a key from then on) the test stops the VM and looks
# at the CPU (scripts/tests/lib/halt-state.sh), three times: each kept sample is halted in the idle
# loop, right after the hlt in IRQ_ON_AND_PAUSE, with interrupts on. A shell that polled for keys
# would keep the CPU running, in ring 3 or in syscall 2, and never let it halt. A stop can land in
# an interrupt handler: then the VM runs on and is looked at again, up to SAMPLE_TRIES times.
# Then the shell still works: blank.elf runs and exits with status 0 and the CPU is halted again.
# The shell runs alongside a program it starts and can be asleep again before the program ends, so
# blank.elf runs a second time: it starts only if a key wakes the sleeping shell once the first one
# has ended and given it the keyboard back.
#
# Env: BOOT_TIMEOUT=60 (to the shell)   RUN_TIMEOUT=30 (for blank.elf)   SAMPLE_TRIES=20

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
SAMPLE_TRIES="${SAMPLE_TRIES:-20}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/halt-state.sh
. ./scripts/tests/lib/kernel-symbols.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/shell-idle
mkdir -p "$OUT"
rm -f "$OUT"/*.txt "$OUT"/*.bin
[ -f bin/os.bin ] && [ -f build/kernelfull.o ] || { echo "shell-idle: run 'make all' first" >&2; exit 1; }

echo "shell-idle: kernel symbols"
kernel_link_or_stop "$OUT" shell-idle IRQ_ON_AND_PAUSE || exit 1
PAUSE_RESUME=$(printf '%08x' $((0x$SYM_PAUSE + 2)))

echo "shell-idle: boot a copy of bin/os.bin"
cp bin/os.bin "$OUT/shell-idle.bin"
qemu_start "$OUT/shell-idle.bin" "$OUT"
blank=none
blank2=none
if wait_shell "$BOOT_TIMEOUT"; then
    for i in 1 2 3; do idle "prompt-$i" || true; done
    if run_program "blank.elf" "$RUN_TIMEOUT"; then
        blank="${Q_STATUS:-none}"
        # The second run needs a key to reach the shell after the first program's end.
        if wait_shell "$RUN_TIMEOUT" && run_program "blank.elf" "$RUN_TIMEOUT"; then
            blank2="${Q_STATUS:-none}"
            if wait_shell "$RUN_TIMEOUT"; then
                for i in 1 2 3; do idle "again-$i" || true; done
            fi
        fi
    fi
fi
qemu_stop || true

for i in 1 2 3; do
    check_that "at the prompt: halted in the idle loop with interrupts on (look $i)" in_idle "prompt-$i"
done
check_that "blank.elf ran from the shell and exited with status 0" test "$blank" = 0
check_that "a key woke the shell after blank.elf ended: the second run exited with status 0" test "$blank2" = 0
for i in 1 2 3; do
    check_that "after the two runs: halted in the idle loop with interrupts on (look $i)" in_idle "again-$i"
done
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
finish shell-idle
