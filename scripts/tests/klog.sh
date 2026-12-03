#!/usr/bin/env bash
#
# The kernel log (kernel/klog/klog.c): a line is "<L> [<ticks>] <subsys>: <text>", lines at or
# above the console level go to the consoles and every line goes to a 16 KiB ring that keeps the
# newest whole lines, a long message is cut to one line, every byte outside printable ASCII
# becomes "?" after formatting (a program's path can't forge a line), klog_copy reads whole lines
# with a cursor and survives a reader that fell behind or a wild cursor, a call from inside klog
# reaches the consoles without touching the ring, and a formatter error leaves no half line.
# The boot line on debugcon and serial is checked in serial-console.sh and release-profile.sh.
#
# Host check only (scripts/tests/host/klog.c): the real klog.c and string.c, stubs for the
# consoles, the tick counter, irqs_disabled and PANIC, under ASan and UBSan.
# Cases: levels, format, wrap, cut, control, copy, nested, formatter, irq.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin klog
host_check klog -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Dsnprintf=kernel_snprintf -Dvsnprintf=kernel_vsnprintf -Ditoa_hex=kernel_itoa_hex -- \
    scripts/tests/host/klog.c kernel/string/string.c kernel/memory/memory.c
host_cases "klog" checks levels format wrap cut control copy nested formatter irq
host_end
