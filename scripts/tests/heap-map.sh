#!/usr/bin/env bash
#
# kheap_init builds the kernel heap from the firmware's memory map, and heap_reserve / heap_count: holes
# and the first 6 MiB stay out of the heap, a table skips a first range that is too small, memory above
# the arch's physical limit is clipped, kfree of a reserved frame changes nothing, and the table lies under the
# boot-time map. Host check only
# (scripts/tests/host/heap-map.c: the real kheap.c and heap.c against a model, under ASan and UBSan).
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin heap-map
host_check heap-map -fsanitize=address,undefined -fno-sanitize-recover=all -DARCH_TEST_DIRECT_MAP_OFFSET=0x200000000000UL -- \
    scripts/tests/host/heap-map.c kernel/memory/heap/kheap.c kernel/memory/heap/heap.c kernel/memory/memory.c kernel/klog/errname.c
host_cases "heap map" checks maps clip early reserve
host_end
