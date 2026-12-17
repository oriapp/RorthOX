#!/usr/bin/env bash
#
# A subdirectory that can't be loaded must not leave a freed directory behind: every failure in
# fat16_load_fat_directory() returns NULL after freeing what it made, and a directory with no
# entries at all is a valid empty directory, not an allocation of 0 bytes.
#
# The test image is the legacy layout (scripts/tests/lib/legacy-fat-image.py history: a 16 MiB
# file under a much bigger BPB volume), whatever layout bin/os.bin has; mtools adds
# dir/sub/blank.elf, a normal empty directory "hollow" (only . and ..), a directory "void" and a
# directory "bad", plus disktest.elf.
# scripts/tests/lib/fatimg.py fills the cluster of "void" with zeros (a zeroed-directory fixture:
# no entries, not even . and .., which mtools never makes) and points "bad" at the first cluster
# past the end of the image file, so reading it fails.
#
# Host check (scripts/tests/host/fat-directory.c): the real file.c, pparser.c, fat16.c and
# streamer.c open 0:/dir/sub/blank.elf with each allocation and then each disk read failing in
# turn, and open the empty, zeroed and bad directories; every failure must return 0 and leave
# nothing allocated, freed twice or written after kfree, and nothing may be allocated after a
# failed read. scripts/tests/open-oom.sh covers the same through the one-level open path.
# QEMU, one boot: disktest.elf starts bad/blank.elf and later void/blank.elf; each launch must give -EIO,
# start nothing, and a key must still reach disktest afterwards (its TAP results, tap.h). The shell
# starts dir/sub/blank.elf and blank.elf, which load. bin/os.bin must not change.
#
# Needs python3. Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=60
#      HOST_OPT=-O0 (the host check's optimization)   HOST_ONLY=1 (stop after the host check)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh
# The legacy image is only the disk (legacy-fat-image.py says why): start bin/kernel.bin through Multiboot.
Q_KERNEL=bin/kernel.bin

PROGRAM=programs/disktest/build/disktest.elf
BLANK_ELF=programs/blank/build/blank.elf
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
host_begin fat-directory "$PROGRAM" "$BLANK_ELF"
rm -f "$OUT"/*.bin "$OUT"/*.elf

IMG="$OUT/fat-directory.bin"
python3 -B scripts/tests/lib/legacy-fat-image.py history "$IMG" > "$OUT/legacy.txt"
mmd -i "$IMG" ::dir ::dir/sub ::hollow ::void ::bad
mcopy -i "$IMG" "$BLANK_ELF" ::dir/sub/blank.elf
mcopy -i "$IMG" "$PROGRAM" ::disktest.elf
$FATIMG info "$IMG" > "$OUT/geometry.txt"
. "$OUT/geometry.txt"
void_cluster=$($FATIMG entry "$IMG" void | sed -n 's/^first_cluster=//p')
file_sectors=$(( (image_bytes + bytes_per_sector - 1) / bytes_per_sector ))
bad_cluster=$(( 2 + (file_sectors + sectors_per_cluster - data_sector + sectors_per_cluster - 1) / sectors_per_cluster ))
bad_sector=$(( data_sector + (bad_cluster - 2) * sectors_per_cluster ))
$FATIMG fill-cluster "$IMG" "$void_cluster" 0 > /dev/null
$FATIMG set-cluster "$IMG" bad "$bad_cluster" > /dev/null
{
    $FATIMG slots "$IMG" hollow | sed 's/^/hollow /'
    $FATIMG slots "$IMG" void | sed 's/^/void /'
    mcopy -n -i "$IMG" ::dir/sub/blank.elf "$OUT/readback-blank.elf"
    cmp -s "$OUT/readback-blank.elf" "$BLANK_ELF" && echo "dir/sub/blank.elf reads back unchanged"
    [ "$bad_sector" -ge $((file_sectors + sectors_per_cluster)) ] && [ "$bad_cluster" -lt $((0xFFF0)) ] &&
        echo "bad points at a data cluster past the end of the image file"
} > "$OUT/fixture.txt" 2>&1 || true
check "fixture: dir/sub/blank.elf reads back unchanged"      "$OUT/fixture.txt" "dir/sub/blank.elf reads back unchanged" line
check "fixture: hollow holds only . and .."                   "$OUT/fixture.txt" "hollow used_slots=2" line
check "fixture: void has no entries at all"                   "$OUT/fixture.txt" "void used_slots=0" line
check "fixture: bad lies past the end of the image"           "$OUT/fixture.txt" "bad points at a data cluster past the end of the image file" line

echo "fat-directory: host check of subdirectory loading"
host_check check -rdynamic -Wl,--wrap=diskstreamer_seek -- scripts/tests/host/fat-directory.c scripts/tests/host/fat-host.c \
    "${HOST_BASE_FILES[@]}" kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- "$IMG" "$BLANK_ELF"
# The failure injections must reach the directory loader: two allocations and two reads per level.
awk '/allocation failures inside fat16_load_fat_directory/ && $2 >= 4 { print "allocations reached" }
     /read failures in dir,/ && $2 >= 2 && $7 >= 2 { print "reads reached" }' "$HOST_LOG" \
    > "$OUT/host-reached.txt" 2> /dev/null || true
check "host check: every subdirectory case passed"               "$HOST_LOG"             "fat-directory host check: 0 of"
check "host check: allocations inside the loader failed in turn" "$OUT/host-reached.txt" "allocations reached" line
check "host check: reads of dir and dir/sub failed in turn"      "$OUT/host-reached.txt" "reads reached" line
# HOST_ONLY=1: stop after the host check (scripts/tests/fat-size.sh runs it that way at -Os).
if [ "${HOST_ONLY:-0}" != 0 ]; then
    host_end
    exit 0
fi

# QEMU, one boot. disktest.elf starts <directory>/blank.elf, which can't be loaded; it waits for a key before and
# after (it says so on the log) and reports -EIO and the second key as TAP results. The launch must start nothing.
# Then the shell starts dir/sub/blank.elf, which can.
QEMU_FLAGS="${QEMU_FLAGS:-} -d trace:ide_sector_read -D $OUT/ide-trace.log"
qemu_start "$IMG" "$OUT"

# disktest <tag> <directory> <n>: disktest.elf starts <directory>/blank.elf (the n-th disktest run of this boot).
# Its log lines go to disktest-<tag>.log, its exit status to status-<tag>.txt.
disktest() {
    local tag="$1" rc=0
    start_program "disktest.elf $2/blank.elf"
    if wait_log '^# ready disktest$' "$RUN_TIMEOUT" $(($3 * 2 - 1)); then
        qemu_cmd "sendkey k"
        if wait_log '^# ready disktest$' "$RUN_TIMEOUT" $(($3 * 2)); then qemu_cmd "sendkey k"; fi
    fi
    end_program "$RUN_TIMEOUT" || rc=1
    cp "$Q_RUN_LOG" "$OUT/disktest-$tag.log"
    echo "status=$Q_STATUS" > "$OUT/status-$tag.txt"
    return $rc
}

if wait_shell "$BOOT_TIMEOUT"; then
    disktest bad bad 1 || true
    wait_shell "$RUN_TIMEOUT" && run_program "dir/sub/blank.elf nested" "$RUN_TIMEOUT" || true
    cp "$Q_RUN_LOG" "$OUT/nested.log"
    echo "status=$Q_STATUS" > "$OUT/status-nested.txt"
    wait_shell "$RUN_TIMEOUT" && disktest void void 2 || true
    wait_shell "$RUN_TIMEOUT" && run_program "blank.elf after" "$RUN_TIMEOUT" \
        && echo "status=$Q_STATUS" > "$OUT/status-after.txt" || true
fi
qemu_stop || true
grep -oE "sector=$bad_sector nsectors=[0-9]+" "$OUT/ide-trace.log" > "$OUT/bad-read.txt" 2> /dev/null || true
for t in bad void nested after; do [ -f "$OUT/status-$t.txt" ] || echo "status=none" > "$OUT/status-$t.txt"; done
for t in bad void nested; do [ -f "$OUT/disktest-$t.log" ] || : > "$OUT/disktest-$t.log"; done
[ -f "$OUT/nested.log" ] || : > "$OUT/nested.log"

check "no kernel panic (debug log)"                    "$Q_LOG"                  "$Q_PANIC" absent
tap_check "bad/blank.elf: -EIO, then a key reaches disktest"  "$OUT/disktest-bad.log"
tap_check "void/blank.elf: -EIO, then a key reaches disktest" "$OUT/disktest-void.log"
check "disktest.elf (bad) exited with status 0"        "$OUT/status-bad.txt"     "status=0" line
check "disktest.elf (void) exited with status 0"       "$OUT/status-void.txt"    "status=0" line
for t in bad void; do
    check_that "$t: the refused launch started nothing, only disktest.elf ended" \
        test "$(grep -c '^# end ' "$OUT/disktest-$t.log")" = 1
done
check "the kernel read the bad directory's sector"     "$OUT/bad-read.txt"       "sector=$bad_sector nsectors=1" line
check "dir/sub/blank.elf started from the shell, status 0" "$OUT/status-nested.txt" "status=0" line
check_that "that run was the program in dir/sub"       grep -qE '^# end .*dir/sub/blank\.elf$' "$OUT/nested.log"
check "blank.elf started after everything, status 0"   "$OUT/status-after.txt"   "status=0" line

check_image_unchanged
finish fat-directory
