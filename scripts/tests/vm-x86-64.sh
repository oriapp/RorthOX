#!/usr/bin/env bash
#
# The x86-64 user address spaces: a process PML4 shares the kernel's entries 256-511 and builds its own lower half
# from heap tables, all or nothing, and the walk the kernel uses for user pointers trusts only P, U and W at every
# level of a canonical lower-half address. Host check only (scripts/tests/host/vm-x86-64.c: the real vm.c on a
# fake direct map, under ASan and UBSan).
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
if [ "$RORTHOX_ARCH" != x86_64 ]; then
    echo "skipped: the user address spaces are the x86-64 kernel's"
    exit 77
fi

# kalloc's MAP_32BIT arena lies in [1, 2) GiB: the fake direct map starts below it (as in user-pages.sh).
host_begin vm-x86-64
host_check vm-x86-64 -fsanitize=address,undefined -fno-sanitize-recover=all -DARCH_TEST_DIRECT_MAP_OFFSET=0x3F000000UL -- \
    scripts/tests/host/vm-x86-64.c scripts/tests/host/kalloc.c kernel/arch/x86_64/vm.c
host_cases "address spaces" checks share map enomem refuse translate free
host_end
