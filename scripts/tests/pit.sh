#!/usr/bin/env bash
# Check the real PIT driver: its fixed 100 Hz programming (divisor 11932, rounded up so a tick is
# never shorter than 10 ms), the milliseconds-to-ticks conversion of sleep, and the IRQ0 tick
# through the real interrupt dispatcher from ring 3 (EOI, count, wake, switch) and from the
# kernel's idle loop in ring 0 (count, wake, return, one EOI, no task state touched).
# Details in scripts/tests/host/pit.c.
# Env: HOST_CC=cc. No QEMU boot in this host check.
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin pit
host_check pit -fsanitize=address -fno-omit-frame-pointer -ffunction-sections -fdata-sections \
    -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -- scripts/tests/host/pit.c
h="$HOST_LOG"
check "no AddressSanitizer report" "$h" "AddressSanitizer" absent
check "PIT programming and registration" "$h" "PIT: divisor 11932, mode 3, IRQ0, at least 10 ms per tick" line
check "port writes 0x36, 0x9c, 0x2e" "$h" "PASS init" line
check "ms to ticks: ceil(ms / 10) + 2, 0 for 0" "$h" "PASS convert" line
check "IRQ0 from ring 3: save, EOI, count, wake, switch" "$h" "PASS tick-3" line
check "IRQ0 from ring 0: count, wake, one EOI, return" "$h" "PASS tick-0" line
check "IRQ1/IRQ7 from ring 3: save, task_page, one EOI" "$h" "PASS irq-3" line
check "IRQ1/IRQ7 from ring 0: no save, no task_page, one EOI" "$h" "PASS irq-0" line
check "every case passed" "$h" "pit host check: 0 of 6 cases failed" line
host_end
