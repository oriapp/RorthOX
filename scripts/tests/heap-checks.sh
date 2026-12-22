#!/usr/bin/env bash
#
# The checks in kmalloc and kfree (kernel/memory/heap/kheap.c, on by CONFIG_HEAP_CHECKS in the debug and
# test builds): a write one past the requested size panics at kfree, a write into a freed block panics at
# the next allocation of it, whole-page allocations have no slack, a free of a pointer that is no
# allocation start changes nothing, and a build with the checks off leaves the heap as it was. The
# whole QEMU suite runs with the checks on; this pins what they find and what they must leave alone.
#
# Host check only (scripts/tests/host/heap-checks.c): the real kheap.c and heap.c over the kernel's
# heap geometry, with stubs for PANIC, klog and print, under ASan and UBSan.
# Cases: overflow freed clean pages badfree refused size, and off in a build with the switch at 0.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

# The direct map as the kernel sees it: frame p at p + 0x200000000000, above the sanitizer's shadow, where the host can map memory.
OFFSET=(-DARCH_TEST_DIRECT_MAP_OFFSET=0x200000000000UL)
SOURCES=(scripts/tests/host/heap-checks.c kernel/memory/heap/kheap.c kernel/memory/heap/heap.c kernel/memory/memory.c kernel/klog/errname.c)

host_begin heap-checks
host_check heap-checks -fsanitize=address,undefined -fno-sanitize-recover=all "${OFFSET[@]}" -- "${SOURCES[@]}"
host_cases "heap checks" checks overflow freed clean pages badfree refused size

# The same sources with CONFIG_HEAP_CHECKS 0, as the release build has them.
mkdir -p "$OUT/off"
printf '#include "%s"\n#undef CONFIG_HEAP_CHECKS\n#define CONFIG_HEAP_CHECKS 0\n' \
    "$PWD/build/config/rorthox-config.h" > "$OUT/off/rorthox-config.h"
host_check heap-checks-off -I "$OUT/off" -fsanitize=address,undefined -fno-sanitize-recover=all "${OFFSET[@]}" -- "${SOURCES[@]}"
host_cases "heap checks off" checks off
host_end
