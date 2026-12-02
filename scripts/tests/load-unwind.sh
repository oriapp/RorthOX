#!/usr/bin/env bash
#
# A program load that fails part way must give back everything the new process took (process,
# program data, stack, task, page directory) and must not publish it: no process slot, no task
# in the list, no change of the current task or of the process that gets the keyboard.
#
# Host check (scripts/tests/host/process-load.c): builds kernel/task/process.c, task.c and
# loader/formats/elfloader.c with the host C compiler, with stand-ins for the file and paging
# layers, and makes each allocation, each fopen/fstat/fread and each mapping of loading
# blank.elf (and a flat binary) into slot 1 fail in turn, next to a running caller in slot 0.
# The stack allocation and the mapping failures can only be picked this way: in QEMU the free
# blocks of fclose() always hold the stack, and mappings fail only for bad addresses.
#
# The QEMU side of the same fix is heap-oom.sh (and open-oom.sh, elf-unwind.sh): programs/oomtest
# expects only the command node to stay taken after a failed load. The task, page directory and
# first page table fit in the blocks fclose() gives back, so only this host check reaches them.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

BLANK_ELF=programs/blank/build/blank.elf
host_begin load-unwind "$BLANK_ELF"
host_check load-unwind -rdynamic -- \
    scripts/tests/host/process-load.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
    kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c \
    kernel/string/string.c kernel/memory/memory.c -- "$BLANK_ELF"
check "host check: every process load case passed" "$HOST_LOG" "process-load host check: 0 of"
host_end
