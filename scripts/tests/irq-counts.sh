#!/usr/bin/env bash
#
# The interrupt counters through syscall 34 (rorthox_irq_counts): one uint32_t per PIC line, IRQ 0
# first, and the call returns 16 whatever the size.
#
# libtest.elf irqs reports every check as a TAP result on the debug log (programs/libtest): a 64-byte
# read returns 16; the keyboard's counter (IRQ 1) has grown after the test sends a key (the program
# writes "# ready libtest" and waits for one); the timer's (IRQ 0) grows by at least 5 across a 100 ms
# sleep and no counter goes back; sizes of 4, 7, 8, 63, 64, 65, 68 and 0xffffffff bytes write as many
# whole counters as fit (at most 16) and nothing around them, also at odd addresses; a size below 4
# gives -EINVARG for any pointer; a NULL, kernel, read-only, freed, across-the-end-of-the-stack or
# across-the-end-of-an-allocation buffer gives -EINVARG and writes nothing. The program must end
# with status 0 and the kernel must not panic. bin/os.bin itself must not change.
#
# The spurious IRQ 7 and 15 counters are not part of the call (irq-spurious.sh checks them).
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for the program)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/libtest/build/libtest.elf
host_begin irq-counts "$PROGRAM"

cp bin/os.bin "$OUT/irq-counts.bin"
mcopy -o -i "$OUT/irq-counts.bin" "$PROGRAM" ::libtest.elf
status=
qemu_start "$OUT/irq-counts.bin" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "libtest.elf irqs"
    # The program writes its ready line and then waits for the key that IRQ 1 must count.
    if wait_log '^# ready libtest$' "$RUN_TIMEOUT"; then
        qemu_cmd "sendkey a"
    fi
    end_program "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-}"
    tap_check "irq_counts results, as the program reports them" "${Q_RUN_LOG:-/dev/null}"
else
    check_failed "the shell became ready"
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "the program ended with status 0" test "$status" = 0
host_end
