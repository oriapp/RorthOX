#!/usr/bin/env bash
#
# The kernel's runtime asserts: KASSERT(cond) and BUG_ON(cond) end in PANIC(message, file, line)
# when they fail, BUG() always does, and none of them does anything (nor evaluates its condition
# twice) when it holds. The QEMU side, a fault before the heap exists, is early-fault.sh.
#
# Host check only (scripts/tests/host/kassert.c): the real kernel/include/kernel/assert.h with a
# PANIC stub. Cases: true, false, bug, once, statement.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin kassert
host_check kassert -fsanitize=address,undefined -fno-sanitize-recover=all -- scripts/tests/host/kassert.c
host_cases "kassert" checks true false bug once statement
host_end
