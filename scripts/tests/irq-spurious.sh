#!/usr/bin/env bash
#
# The interrupt counters and the spurious IRQ 7 / IRQ 15 rule, on the real interrupt dispatcher
# (kernel/interrupt/interrupt.c) and the real PIC code (kernel/arch/x86/idt/pic.c) over a model of the two 8259As
# (scripts/tests/host/irq-spurious.c, AddressSanitizer and UBSan). The model records every port
# access, so the check is the port protocol:
#   - IRQ 7 or 15 whose IR7 is not in service is spurious: the in-service register is read (OCW3 0x0B,
#     a read, OCW3 0x0A back, before any EOI); IRQ 7 gets no EOI, IRQ 15 an EOI to the master only;
#     no callback runs and irq_count of the line does not change (the spurious counters do), and the
#     task's page directory still comes back on the way to ring 3;
#   - a real IRQ 7 or 15 gets the same read, the EOIs (slave, then master), its callback and its count;
#   - the other lines do no read and no OCW3, one EOI, one count;
#   - kernel_page runs before a counter changes, a callback sees its line counted already.
# Every case runs from ring 3 and from ring 0 (the idle loop). QEMU never makes a spurious IRQ except in
# races no test can bring about, which is why this is a host check.
#
# Env: HOST_CC=cc. No QEMU boot.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin irq-spurious
host_check irq-spurious $HOST_UBSAN -fno-omit-frame-pointer -ffunction-sections -fdata-sections \
    -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -- scripts/tests/host/irq-spurious.c
# Each case ran from ring 3 ("<case>-3") and from ring 0 ("<case>-0") and passed in both.
cases=(hot real7 real15 spur7 spur15 order other wrap snapshot)
for c in "${cases[@]}"; do
    check_that "irq counters and spurious IRQs: $c (ring 3 and ring 0)" \
        bash -c 'grep -qE "^  $1-3: [1-9][0-9]* checks, 0 failed\$" "$2" && grep -qE "^  $1-0: [1-9][0-9]* checks, 0 failed\$" "$2"' _ "$c" "$HOST_LOG"
done
check_that "every case ran and passed" grep -qx "irq-spurious host check: 0 of $((2 * ${#cases[@]})) cases failed" "$HOST_LOG"
host_end
