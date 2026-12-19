#!/usr/bin/env bash
#
# spawn's argument block (docs/processes.md "Starting programs"): the kernel's parser
# argument_block_parse (kernel/task/args.c), which turns the block into the nodes syscall 7 uses.
# Host only, no QEMU; spawn-start.sh runs the real kernel.
#
# scripts/tests/host/argument-block.c with the sanitizers: fixed blocks with their verdict (1, 32
# and 33 words, 511- and 512-byte words, empty words, a missing last NUL, bytes after it, 4096 and
# 4097 bytes), then random blocks against a model of the rules written in the check, and for every
# accepted block the nodes against the input (seed and count below).
#
# Env: SPAWN_BLOCKS_SEED=1   SPAWN_BLOCKS_COUNT=20000   HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

SEED="${SPAWN_BLOCKS_SEED:-1}"
COUNT="${SPAWN_BLOCKS_COUNT:-20000}"
host_begin spawn-blocks kernel/task/args.c

echo "spawn-blocks: host check, seed $SEED, $COUNT random blocks"
host_check argument-block $HOST_UBSAN -- scripts/tests/host/argument-block.c kernel/task/args.c -- "$SEED" "$COUNT"
host_cases "host check" checks table random
host_end
