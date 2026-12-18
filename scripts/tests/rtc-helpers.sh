#!/usr/bin/env bash
#
# RTC time helpers in kernel/time/rtc/rtc.h: getformattedtime and gettime return an allocated,
# terminated string that fits its allocation (or NULL when an allocation fails, leaving nothing
# allocated), and printtime prints the clock with leading zeros without using the heap.
#
# Host check only (no QEMU): scripts/tests/host/rtc-helpers.c includes the real rtc.h and builds it
# with the real kernel/string/string.c (formatting names prefixed with kernel_, as in
# formatting.sh) and the test heap scripts/tests/host/kalloc.c. Results and format strings end at
# an unmapped page, every case runs in its own process with a time limit.
# Cases:
#   tokens      h m s (leading zero) and H M S (leading space) alone and in clock formats, at
#               several times, also out-of-range values of 100 to 255 (three digits)
#   repeat      repeated tokens: the text is longer than the format (up to 8192 characters)
#   literals    every other byte is copied as it is (%, backslashes, bytes above 0x7f)
#   empty       an empty format gives an empty string
#   alloc_fail  each allocation failing in turn: NULL, nothing left allocated (also gettime)
#   gettime     "H:M:S" without padding, up to 255:255:255
#   printtime   a fake CMOS (BCD, binary, 12-hour): "System Time: " in light green, then
#               HH:MM:SS and a newline, no heap allocation
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin rtc-helpers
host_check rtc-helpers -fsanitize=signed-integer-overflow -fno-sanitize-recover=all \
    -Dsnprintf=kernel_snprintf -Dvsnprintf=kernel_vsnprintf -- \
    scripts/tests/host/rtc-helpers.c scripts/tests/host/kalloc.c kernel/string/string.c kernel/memory/memory.c \
    kernel/time/rtc/rtc.c
for c in tokens repeat literals empty alloc_fail gettime printtime; do
    check "$c" "$HOST_LOG" "PASS $c" line
done
check "every case ran and passed" "$HOST_LOG" "rtc helpers host check: 0 of 7 cases failed" line
host_end
