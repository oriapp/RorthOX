#!/usr/bin/env bash
#
# The panic report names the syscall the kernel was running and the words the program passed
# (panic_report in kernel/arch/i686/panic.c): "syscall: 13 file_open(0x00401000, 0x00000001)", one
# word per argument of the call. The words come from the copy of the call that the dispatcher keeps
# (current_syscall_args); a copy marked "no call" or belonging to another call is never shown, a
# pointer argument is printed as a number and not read, and a call without a name or no call at all
# has no words. The "irqs:" line shows the lines of the two PICs that have had interrupts as <irq>:<count>,
# the spurious IRQ 7 and 15 apart, and where they do not all fit one report line it says so instead of
# cutting them silently (cases irqs-none, irqs-some, irqs-full).
#
# Host check only (scripts/tests/host/panic-syscall.c): the real panic.c, stubs for the consoles, the
# task, the kernel log and the two tables of the dispatcher, under ASan and UBSan. The report is read
# through its public entry point, panic_report. Cases: words, pointers, none, six, cleared,
# unnamed, idle, irqs-none, irqs-some, irqs-full.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin panic-syscall
host_check panic-syscall $HOST_UBSAN -- scripts/tests/host/panic-syscall.c
host_cases "panic syscall line" checks words pointers none six cleared unnamed idle
host_cases "panic irqs line" checks irqs-none irqs-some irqs-full
check_that "every case ran and passed" grep -qx "panic-syscall host check: 0 of 10 cases failed" "$HOST_LOG"
host_end
