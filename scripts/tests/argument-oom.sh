#!/usr/bin/env bash
#
# Running a command with arguments (syscall 7) must not start or publish the new process until
# its arguments are copied. If copying them fails, the syscall must give back the new process
# and the copies made so far, and leave the caller running with the keyboard.
#
# 1. Host check (scripts/tests/host/system-command.c): builds kernel/isr80h/process.c,
#    kernel/task/process.c, task.c and loader/formats/elfloader.c with the host C compiler, and
#    makes each allocation, each fopen/fstat/fread and each mapping of
#    "blank.elf arg-one arg-two" fail in turn, then checks a launch where nothing fails.
# 2. QEMU: the "arg..." cases of programs/oomtest, run through heap-oom.sh: oomtest.elf builds
#    the command list first, then leaves room for the whole new process (1035 + E + D blocks) plus
#    0 to 3 blocks, so allocating argv or one of the three argument copies fails. The syscall
#    must return -ENOMEM and keep no block, blank.elf must not start,
#    the next key must still reach oomtest, and blank.elf must start from the shell afterwards.
# bin/os.bin itself must not change.
#
# Env: HOST_CC=cc   ARGUMENT_OOM_CASES="argv ..." (run only these QEMU cases)
#      and the heap-oom.sh variables (BOOT_TIMEOUT, RUN_TIMEOUT)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
BLANK_ELF=programs/blank/build/blank.elf

echo "argument-oom: host check of syscall 7"
host_begin argument-oom "$BLANK_ELF"
host_check argument-oom -rdynamic -- \
    scripts/tests/host/system-command.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
    kernel/isr80h/process.c kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c \
    kernel/string/string.c kernel/memory/memory.c -- "$BLANK_ELF"
check "host check: every syscall 7 case passed" "$HOST_LOG" "system-command host check: 0 of"
# The host results are complete here; heap-oom.sh writes its own list below.
echo "1..$Q_CHECKS"

if OOM_SUITE=argument-oom OOM_CASES="${ARGUMENT_OOM_CASES:-argv arg1 arg2 arg3}" bash scripts/tests/heap-oom.sh; then
    qemu_rc=0
else
    qemu_rc=$?
fi

if [ "$failures" -ne 0 ]; then
    echo "# argument-oom: the host check failed" >&2
    exit 1
fi
exit "$qemu_rc"
