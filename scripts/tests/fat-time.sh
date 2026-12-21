#!/usr/bin/env bash
#
# The dates the filesystem writes into directory entries (fat16.c: creation, last modification and
# access, from the CMOS clock), and the FAT time words they are made of (kernel/fs/fat/fattime.h).
# Host checks only, no QEMU.
#
# scripts/tests/host/fat-time-codec.c: fat_time_encode alone. The hand-computed words of the spec
# (the 1980 fallback, the image epoch, a leap day, odd and even seconds, the ends of a day, a year,
# the RTC's years and FAT's), the leap rule (2000 and 2104 have a 29 February, 2026 and 2100 do
# not), every field one past its range, and every date and time of day against the host's calendar.
#
# scripts/tests/host/fat-time.c: the real file.c, fat16.c and vfat.c on the image disk model, with
# a clock the check controls and counts. Create (syscall 13 and 25 paths), mkdir (entry, `.` and
# `..`), truncate, write, rename of files and a directory, reads, listing and removing, a clock
# that fails or gives a time FAT can't hold: the exact words in the entry's bytes, the number of
# clock reads of each operation, and the entry of the directory the operation ran in left alone.
# (file-dates.sh reads what a guest leaves on the disk with an independent reader and fsck.fat.)
#
# The fixture is bin/os.bin plus files and directories mtools dated 2023-11-14 22:13:20 UTC (a
# SOURCE_DATE_EPOCH of its own: fat-time.c holds the FAT words, so a change of the shipped image's epoch
# leaves it alone). Needs mtools. Env: HOST_CC=cc   HOST_OPT=-O0

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
host_begin fat-time
FIX="$OUT/fixture.img"
rm -f "$FIX"

echo "fat-time: the encoder"
host_check codec -- scripts/tests/host/fat-time-codec.c
check "codec: every case passed" "$HOST_LOG" "fat-time codec: " present
check "codec: no failed case" "$HOST_LOG" "FAIL " absent

echo "fat-time: fixture"
cp bin/os.bin "$FIX"
printf 'old file\n' > "$OUT/OLD.TXT"
printf 'appendable\n' > "$OUT/APP.TXT"
(
    export TZ=UTC SOURCE_DATE_EPOCH=1700000000
    mmd -i "$FIX" ::T ::M ::E ::T/DIRX
    mcopy -i "$FIX" "$OUT/OLD.TXT" "$OUT/APP.TXT" ::T/
    mattrib -i "$FIX" -a ::T/OLD.TXT
) > "$OUT/fixture.log" 2>&1 && echo built > "$OUT/fixture.txt" || sed 's/^/  /' "$OUT/fixture.log"
check "fixture built by mtools" "$OUT/fixture.txt" "built" line

echo "fat-time: host check"
host_check check $HOST_UBSAN -- scripts/tests/host/fat-time.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- "$FIX"
check "host check: no failed check line" "$HOST_LOG" "FAIL " absent
host_cases "host check" checks create create-long mkdir truncate write untouched rename clock-fails

host_end
