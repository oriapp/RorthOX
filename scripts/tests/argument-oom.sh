#!/usr/bin/env bash
#
# Running a command with arguments (syscall 7) must not start or publish the new process until
# its arguments are copied. If copying them fails, the syscall must give back the new process
# and the copies made so far, and leave the caller running with the keyboard.
#
# Host check (scripts/tests/host/system-command.c): builds kernel/isr80h/process.c,
# kernel/task/process.c, task.c and loader/formats/elfloader.c with the host C compiler, and
# makes each allocation, each fopen/fstat/fread and each mapping of
# "blank.elf arg-one arg-two" fail in turn, then checks a launch where nothing fails.
# The argument copies can only be picked this way: in QEMU they fit in the blocks the freed ELF
# file and fclose() give back, so programs/oomtest can't make them fail by a count of free blocks.
#
# Env: HOST_CC=cc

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
host_end
