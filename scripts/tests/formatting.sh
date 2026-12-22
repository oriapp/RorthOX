#!/usr/bin/env bash
#
# Kernel text formatting (K11): the buffer formatter (snprintf, vsnprintf) is one bounded function
# that never calls itself, itoa_hex puts the digits in the right order, and the terminal's
# print_hex and printf("%x") show all eight digits of the value. The kernel has no unbounded
# buffer formatter: sprintf and vsprintf are not in build/kernel.map (snprintf and vsnprintf are).
#
# Host check only (no QEMU): scripts/tests/host/formatting.c builds the real
# kernel/string/string.c and kernel/arch/x86/tty.c with the host C compiler. The formatting
# functions of string.c get a kernel_ prefix, so the check can't call the C library's by mistake.
# Every destination, format string and %s argument ends at an unmapped page, every case runs in
# its own process with a time limit, and signed overflow stops the case (-fsanitize).
# Cases:
#   api              snprintf, vsnprintf (the va_list function directly)
#   empty            empty output, size 0 with a NULL destination, size 1; a NULL destination
#                    with a size above 0 returns -1 and writes nothing
#   truncate         a mixed format at every size from 0 to its length + 2: return value, text,
#                    NUL, nothing written after the size or before the buffer
#   pad              %02d (0, 7, 12, 123, negatives, INT_MIN) and the RTC time format
#   limits           %d %i %u %x %X at 0, INT_MAX, INT_MIN, UINT_MAX and high-bit values
#   char             %c with a zero byte is output and counted
#   string           %s ending at a page end, %s of NULL
#   unsupported      widths, flags, length modifiers, %p %f %n %q: -1, a terminated prefix, no
#                    write through an argument
#   trailing         a lone % at the end prints %; "%0" and "%02" at the end are not read past
#   int_max          an output of exactly INT_MAX characters, and one more (-1)
#   itoa_hex         digits in order, negatives, INT_MIN, bases 2, 10, 16, 36 (exact-size buffers)
#   itoa_base        bases 0, 1, -16, 37, 100 give an empty string
#   print_hex        0x and eight uppercase digits on the screen
#   printf_hex       kernel printf("%x") shows the same and counts 10
#   printf_trailing  kernel printf with a % at the end of a format that ends at a page end
#   printf_others    %i %s %b %q %B, newlines and scrolling keep their output and count
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
# int_max sends about 4 billion characters through the formatter: at -O0 that is 8 s of CPU, too close to its 60 s limit on a busy 2-CPU runner.
HOST_OPT=${HOST_OPT:--O2}
. ./scripts/qemu-lib.sh

host_begin formatting build/kernel.map
# tty.c reaches the VGA page through phys_to_virt, and the fixture maps the page at its physical
# address: a direct map at 0 on every architecture.
host_check formatting -fsanitize=signed-integer-overflow -fno-sanitize-recover=all -DARCH_TEST_DIRECT_MAP_OFFSET=0UL \
    -Dsnprintf=kernel_snprintf -Dvsnprintf=kernel_vsnprintf -Ditoa_hex=kernel_itoa_hex -- \
    scripts/tests/host/formatting.c kernel/string/string.c kernel/memory/memory.c
# The formatter under test is the kernel's: the three functions are in the host binary under their kernel_ names.
echo "kernel functions=$(nm "$OUT/host-formatting" 2> /dev/null | grep -cE ' T kernel_(vsnprintf|snprintf|itoa_hex)$' || true)" > "$OUT/symbols.txt"
# The kernel itself: the bounded formatters are linked, the unbounded ones are gone.
map_count() { grep -cE "^ +0x[0-9a-f]+ +($1)\$" build/kernel.map || true; }
{
    echo "bounded=$(map_count 'snprintf|vsnprintf')"
    echo "unbounded=$(map_count 'sprintf|vsprintf')"
} > "$OUT/kernel-map.txt"

check "the kernel's three formatting functions are linked" "$OUT/symbols.txt" "kernel functions=3" line
check "the kernel has snprintf and vsnprintf"            "$OUT/kernel-map.txt" "bounded=2" line
check "the kernel has no sprintf or vsprintf"            "$OUT/kernel-map.txt" "unbounded=0" line
for c in api empty truncate pad limits char string unsupported trailing int_max itoa_hex itoa_base \
         print_hex printf_hex printf_trailing printf_others; do
    check "$c" "$HOST_LOG" "PASS $c" line
done
check "every case ran and passed" "$HOST_LOG" "formatting host check: 0 of 16 cases failed" line
host_end
