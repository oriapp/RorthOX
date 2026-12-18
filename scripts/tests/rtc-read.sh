#!/usr/bin/env bash
#
# rtc_read() of kernel/time/rtc/rtc.c, the one reader of the CMOS clock, against a fake clock on
# ports 0x70/0x71 (scripts/tests/host/rtc-read.c, scripts/tests/host/cmos-model.h). Host check only
# (no QEMU), ASan + UBSan. QEMU's own clock is always BCD and 24 hours, so the other modes, the
# update flag, a clock that ticks over under the reader and a dead battery are only reachable here.
# The expected values are written down or encoded in the check, not taken from the reader. Cases:
#   modes        BCD and binary, 24 and 12 hours, every hour, minute, second, day, month and year
#                one at a time, also with the unrelated bits of status B set
#   hours        the hour bytes of 12-hour clocks by hand: 12 AM is 0, 12 PM is 12, 1 PM is 13
#   invalid      a bad BCD digit, a second or minute of 60 and more, hour 24, day 0 and 32, month 0
#                and 13, year 100, a 12-hour hour of 0 or above 12, bit 7 on a 24-hour hour: -EIO,
#                the result (in a read-only page) untouched
#   vrt          status D bit 7 clear (power lost): -EIO
#   uip          the update flag set for 1 to 50,000 reads at the start and after the first pass is
#                waited for; no time byte is read while it shows; stuck for good: -EIO after a
#                bounded number of reads
#   changing     passes that differ are read again; passes that never agree end in -EIO after a few
#                tries
#   torn         the clock goes from 2026-12-31 23:59:59 to 2027-01-01 00:00:00 after any of the first
#                30 time bytes: the result is one instant whole, never a mix, and the new one when the
#                tick came within the first two passes
#   mode-change  status B changes from BCD to binary between two passes: the result follows the
#                two equal passes
#   ports        only ports 0x70 and 0x71, the data port never written, NMI left enabled, the
#                update flag read before every pass, few reads
# Each case runs in its own process with a time limit.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin rtc-read
host_check rtc-read $HOST_UBSAN -fno-omit-frame-pointer -- scripts/tests/host/rtc-read.c
host_cases "rtc-read" checks modes hours invalid vrt uip changing torn mode-change ports
check "every case passed" "$HOST_LOG" "rtc-read host check: 0 cases failed" line
host_end
