#!/usr/bin/env bash
# The kernel's wait queues (FIFO lists of tasks blocked inside the kernel, woken by wake_up_one,
# wake_up_all or a passed deadline) and the block/resume path under them. Host check only, no
# QEMU: the real kernel/task/task.c runs against a model of FIFO queues, with only the assembly
# that switches kernel stacks replaced. The cases are listed in scripts/tests/host/wait-queue.c.
# Env: HOST_CC=cc
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin wait-queue
host_check wait-queue -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -- \
    scripts/tests/host/wait-queue.c scripts/tests/host/kalloc.c kernel/task/task.c kernel/memory/memory.c
h="$HOST_LOG"
check "no AddressSanitizer report" "$h" "AddressSanitizer" absent
check "no undefined behaviour" "$h" "runtime error" absent
host_cases "wait queue" cases fifo all deadline queues resume idle random asserts
check "every case passed" "$h" "wait-queue host check: 0 cases failed" line
host_end
