#!/usr/bin/env bash
#
# File dates end to end: files and directories the guest makes or changes carry the CMOS clock's date
# and time, a rename leaves them alone, and the files the image ships carry the image epoch in UTC.
#
# programs/datetest (only in the copy of the image this test boots) creates a file with open (13) and
# one with open_long (25), makes a directory (22), appends to a file, truncates one, renames one (21)
# and reads it; every call's result is a TAP line on the debug log. The clock starts at 2031-07-15
# 10:20 (-rtc base=...,clock=vm), so the dates can only come from it: after the guest stops, the
# entries are read from the image by scripts/tests/lib/dirent_times.py, which shares no code with the
# kernel. The files the test made before the run (mtools, 2023-11-14 22:13:20 in UTC) show what stays:
# the creation time of a file that is written, the whole entry of a file that is renamed.
# What one operation stamps is one clock reading, so a new entry's creation and modification times
# are equal, and so are the `.` and `..` records' of a new directory (fat-time.sh counts the reads).
#
# No QEMU: every entry bin/os.bin ships (the root, bin/) is dated IMAGE_DATE_EPOCH in UTC, whatever
# the build machine's time zone. The expected words are worked out from IMAGE_DATE_EPOCH here, so the
# test follows the config value. The fixture files get an epoch of their own.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

PROGRAM=programs/datetest/build/datetest.elf
host_begin file-dates "$PROGRAM"
READER=scripts/tests/lib/dirent_times.py
IMG="$OUT/dates.img"
Q="$OUT/qemu"
rm -rf "$Q" "$IMG"
mkdir -p "$Q"

# entry <path>: the fields of an entry of the guest's image, "cdate ctime tenths adate mdate mtime attr size name".
entry() { python3 -B "$READER" entry "$IMG" "$1"; }
# field <entry line> <n>: field n (1 = created date, 2 = created time, 3 = tenths, 4 = access date, 5 = modified
# date, 6 = modified time, 7 = attribute, 8 = size).
field() { echo "$1" | cut -d' ' -f"$2"; }
# stamps <entry line> [<last field>]: the time fields (the first six, or up to the last one given).
stamps() { echo "$1" | cut -d' ' -f1-"${2:-6}"; }
# in_window <date> <time>: 2031-07-15 between 10:20 and 10:35 (the clock's start and the next 15 minutes).
in_window() {
    local minutes=$(( ($2 >> 11) * 60 + (($2 >> 5) & 63) ))
    [ "$1" = 0x66ef ] && [ "$minutes" -ge 620 ] && [ "$minutes" -le 635 ]
}
created_now() { in_window "$(field "$1" 1)" "$(field "$1" 2)"; }
modified_now() { in_window "$(field "$1" 5)" "$(field "$1" 6)"; }
created_is_modified() { [ "$(field "$1" 1) $(field "$1" 2)" = "$(field "$1" 5) $(field "$1" 6)" ]; }
is_directory() { [ "$(field "$1" 7)" = 16 ]; }
access_is_modified_date() { [ "$(field "$1" 4)" = "$(field "$1" 5)" ]; }
tenths_ok() { [ "$(field "$1" 3)" = 0 ] || [ "$(field "$1" 3)" = 100 ]; }
# Written after it was created, on the same day: the modified time is not before the creation time.
modified_after_created() { [ "$(field "$1" 5)" = "$(field "$1" 1)" ] && [ $(( $(field "$1" 6) )) -ge $(( $(field "$1" 2) )) ]; }
same_creation() { [ "$(stamps "$1" 3)" = "$(stamps "$2" 3)" ]; }

echo "file-dates: image epoch of the shipped files"
python3 -B "$READER" list bin/os.bin "" bin > "$OUT/shipped.txt"
# The FAT words of the epoch the image was built with (the Makefile's SOURCE_DATE_EPOCH, else IMAGE_DATE_EPOCH),
# in UTC: date, time of day in 2 s steps, and the tenths byte, which mtools leaves 0.
epoch="${SOURCE_DATE_EPOCH:-$IMAGE_DATE_EPOCH}"
words=$(python3 -c '
import datetime, sys
t = datetime.datetime.fromtimestamp(int(sys.argv[1]), datetime.timezone.utc)
date = (t.year - 1980) << 9 | t.month << 5 | t.day
print("0x%04x 0x%04x" % (date, t.hour << 11 | t.minute << 5 | t.second // 2))
' "$epoch")
awk -v want="$words" '{ split(want, w, " "); if ($1 != w[1] || $2 != w[2] || $3 != 0 || $4 != w[1] || $5 != w[1] || $6 != w[2]) print "wrong: " $0 }' \
    "$OUT/shipped.txt" > "$OUT/shipped-wrong.txt"
check_that "bin/os.bin: the shipped entries (root and bin) were listed" test -s "$OUT/shipped.txt"
check "bin/os.bin: every shipped entry is dated the build's epoch in UTC" "$OUT/shipped-wrong.txt" "wrong:" absent

echo "file-dates: fixture"
cp bin/os.bin "$IMG"
printf 'old file\n' > "$OUT/OLD.TXT"
printf 'appendable\n' > "$OUT/APP.TXT"
printf 'truncate me\n' > "$OUT/TRUNC.TXT"
(
    export TZ=UTC SOURCE_DATE_EPOCH=1700000000
    mmd -i "$IMG" ::T
    mcopy -i "$IMG" "$OUT/OLD.TXT" "$OUT/APP.TXT" "$OUT/TRUNC.TXT" ::T/
    mcopy -i "$IMG" "$PROGRAM" ::datetest.elf
) > "$OUT/fixture.log" 2>&1 && echo built > "$OUT/fixture.txt" || sed 's/^/  /' "$OUT/fixture.log"
check "fixture built by mtools" "$OUT/fixture.txt" "built" line
old=$(entry T/OLD.TXT)
# 2023-11-14 22:13:20: date (2023 - 1980) << 9 | 11 << 5 | 14, time 22 << 11 | 13 << 5 | 10.
check_that "fixture: the files mtools made carry the fixture epoch" test "$(stamps "$old")" = "0x576e 0xb1aa 0 0x576e 0x576e 0xb1aa"
tdir=$(entry T)
app=$(entry T/APP.TXT)
trunc=$(entry T/TRUNC.TXT)

echo "file-dates: QEMU (clock from 2031-07-15 10:20)"
status=none
QEMU_FLAGS="${QEMU_FLAGS:-} -rtc base=2031-07-15T10:20:00,clock=vm" qemu_start "$IMG" "$Q"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "datetest.elf make" "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-none}"
    cp "${Q_RUN_LOG:-/dev/null}" "$Q/datetest.log"
else
    check_failed "the shell became ready"
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
tap_check "datetest.elf make: every call gave what the contract says" "$Q/datetest.log"
check_that "datetest.elf make exited with status 0" test "$status" = 0

echo "file-dates: the image, from outside"
new=$(entry T/NEW.TXT)
check_that "open (13): the created file's creation date and time are the clock's" created_now "$new"
check_that "open (13): the tenths byte is 0 or 100" tenths_ok "$new"
check_that "write: the modified time is the clock's and not before the creation" modified_after_created "$new"
check_that "write: the access date is the modified date" access_is_modified_date "$new"
long=$(entry "T/Long name.txt")
check_that "open_long (25): created and modified at one time, the clock's" created_now "$long"
check_that "open_long (25): creation and modification are the same reading" created_is_modified "$long"
check_that "open_long (25): the access date is the modified date" access_is_modified_date "$long"
sub=$(entry T/SUB)
check_that "mkdir (22): a directory" is_directory "$sub"
check_that "mkdir (22): created by the clock" created_now "$sub"
check_that "mkdir (22): creation and modification are the same reading" created_is_modified "$sub"
python3 -B "$READER" dots "$IMG" T/SUB | cut -d' ' -f1-6 | sort -u > "$Q/dots.txt"
check_that "mkdir (22): its . and .. records carry the entry's stamps" test "$(cat "$Q/dots.txt")" = "$(stamps "$sub")"
app_after=$(entry T/APP.TXT)
check_that "append: modified by the clock, access date the modified date" modified_now "$app_after"
check_that "append: the access date is the modified date" access_is_modified_date "$app_after"
check_that "append: creation kept" same_creation "$app_after" "$app"
trunc_after=$(entry T/TRUNC.TXT)
check_that "truncate: modified by the clock" modified_now "$trunc_after"
check_that "truncate: creation kept" same_creation "$trunc_after" "$trunc"
check_that "truncate: the file is empty" test "$(field "$trunc_after" 8)" = 0
moved=$(entry T/MOVED.TXT)
check_that "T's own entry is unchanged by everything done inside it" test "$(entry T)" = "$tdir"
check_that "rename (21): the moved file keeps every time field it had" test "$(stamps "$moved")" = "$(stamps "$old")"
python3 -B "$READER" list "$IMG" T > "$Q/t-list.txt" && echo listed > "$Q/t-listed.txt" || echo "list failed" > "$Q/t-listed.txt"
check "rename (21): the reader listed T" "$Q/t-listed.txt" "listed" line
check "rename (21): the new name is in T's listing" "$Q/t-list.txt" "T/MOVED.TXT" present
check "rename (21): the old name is no longer in T" "$Q/t-list.txt" "T/OLD.TXT" absent
fsck_clean "fsck.fat: the image the guest left is clean" "$IMG" "$(python3 -B "$READER" clusters "$IMG")" "$OUT/fsck-final.log"

host_end
