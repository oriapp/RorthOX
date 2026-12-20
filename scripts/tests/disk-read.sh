#!/usr/bin/env bash
#
# Disk reads must check the drive's status and stop on an error, and the byte streamer must read
# only the sectors it needs, without a stack frame per sector.
#
# Host checks (scripts/tests/host/disk-ata.c and disk-stream.c): the real kernel/disk/disk.c
# against a model of the IDE ports (no task file writes while BSY or DRQ is set, no data without
# DRQ, ERR/DF/stuck BSY/missing DRQ give -EIO within a bounded number of status reads, counts of
# 1-256 and LBAs inside 28 bits only), and the real kernel/disk/streamer.c on a model disk (no
# extra sector at an exact boundary, no read for 0 bytes, bad positions and lengths refused, the
# stack doesn't grow with the length). The kernel's own streamer.o must not call itself.
# Writes (host/disk-write.c and disk-stream.c): WRITE SECTORS, FLUSH CACHE and IDENTIFY DEVICE on
# the same kind of port model (DRQ before every sector, errors at every phase, flush with its own
# limit, the sector count from IDENTIFY, refusals before any port), and streamer writes that keep
# the bytes around a partial sector, write whole sectors without reading them first and stop at
# the first failed read or write.
#
# QEMU: build the legacy layout (scripts/tests/lib/legacy-fat-image.py history: a 16 MiB file under
# a much bigger BPB volume, the kernel of this build), add programs/disktest and a copy of
# blank.elf (debug info stripped, to keep it under one cluster) named diskbad.elf, and point
# diskbad.elf's first cluster past the end of the image file (its size is below one cluster,
# so no FAT entry is read). disktest.elf starts diskbad.elf
# with syscall 7: QEMU's IDE fails that read with ERR, which used to hang the kernel waiting for
# DRQ. The syscall must return -EIO (disktest.elf reports it as a TAP result, tap.h), the keyboard
# must still reach disktest, and blank.elf must start afterwards. QEMU's ide_sector_read trace shows
# the kernel asked for that sector.
# bin/os.bin must not change.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=60 (for each step of disktest and blank.elf)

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
host_begin disk-read "$PROGRAM" "$BLANK_ELF" build/disk/streamer.o
rm -f "$OUT"/*.bin "$OUT"/*.elf

echo "disk-read: host checks of disk.c and streamer.c"
host_check disk-ata -- scripts/tests/host/disk-ata.c kernel/disk/disk.c kernel/memory/memory.c
check "ATA host check: every port case passed"  "$HOST_LOG"  "disk-ata host check: 0 of"
host_check disk-write -- scripts/tests/host/disk-write.c kernel/disk/disk.c kernel/memory/memory.c
check "ATA write host check: every write/flush/IDENTIFY case passed"  "$HOST_LOG"  "disk-write host check: 0 of"
host_check disk-stream -- scripts/tests/host/disk-stream.c scripts/tests/host/kalloc.c kernel/disk/streamer.c kernel/memory/memory.c
check "streamer host check: every case passed"  "$HOST_LOG"  "disk-stream host check: 0 of"

# The kernel build of diskstreamer_read must not call itself (one stack frame per sector).
i686-elf-objdump -dr build/disk/streamer.o > "$OUT/streamer-objdump.txt"
awk '/^[0-9a-f]+ <diskstreamer_read>:/ { on = 1; next } /^[0-9a-f]+ <.*>:/ { on = 0 } on' \
    "$OUT/streamer-objdump.txt" > "$OUT/streamer-read.txt"
if [ -s "$OUT/streamer-read.txt" ]; then
    if grep -qE 'R_386_PC32[[:space:]]+diskstreamer_read$' "$OUT/streamer-read.txt"; then
        echo "calls itself" > "$OUT/streamer-calls.txt"
    else
        echo "no self call" > "$OUT/streamer-calls.txt"
    fi
else
    echo "diskstreamer_read not found" > "$OUT/streamer-calls.txt"
fi
check "kernel streamer.o: diskstreamer_read does not call itself" "$OUT/streamer-calls.txt" "no self call" line

# The test image: disktest.elf, and diskbad.elf with its first cluster past the end of the file.
python3 -B scripts/tests/lib/legacy-fat-image.py history "$OUT/disk-read-before.bin" > "$OUT/legacy.txt"
mcopy -i "$OUT/disk-read-before.bin" "$PROGRAM" ::disktest.elf
i686-elf-objcopy --strip-debug "$BLANK_ELF" "$OUT/diskbad.elf"
mcopy -i "$OUT/disk-read-before.bin" "$OUT/diskbad.elf" ::diskbad.elf
$FATIMG info "$OUT/disk-read-before.bin" > "$OUT/geometry.txt"
$FATIMG entry "$OUT/disk-read-before.bin" diskbad.elf > "$OUT/diskbad-entry.txt"
. "$OUT/geometry.txt"
. "$OUT/diskbad-entry.txt"
# First cluster whose first sector lies at least one cluster past the last (partial) sector of the file.
file_sectors=$(( (image_bytes + bytes_per_sector - 1) / bytes_per_sector ))
bad_cluster=$(( 2 + (file_sectors + sectors_per_cluster - data_sector + sectors_per_cluster - 1) / sectors_per_cluster ))
bad_sector=$(( data_sector + (bad_cluster - 2) * sectors_per_cluster ))
cp "$OUT/disk-read-before.bin" "$OUT/disk-read.bin"
$FATIMG set-cluster "$OUT/disk-read.bin" diskbad.elf "$bad_cluster" > /dev/null
echo "diskbad.elf: $size bytes, cluster $first_cluster -> $bad_cluster (sector $bad_sector, image $file_sectors sectors)"
{
    [ "$size" -lt "$cluster_bytes" ] && echo "diskbad.elf fits in one cluster"
    [ "$bad_sector" -ge $((file_sectors + sectors_per_cluster)) ] && [ "$bad_cluster" -lt $((0xFFF0)) ] &&
        echo "bad cluster is a data cluster past the end of the image file"
    # Only the two bytes of the first cluster field may differ from the unpatched copy.
    changed=$(cmp -l "$OUT/disk-read-before.bin" "$OUT/disk-read.bin" | awk '{ print $1 - 1 }' | tr '\n' ' ' || true)
    for b in $changed; do
        [ "$b" -eq $((entry_offset + 26)) ] || [ "$b" -eq $((entry_offset + 27)) ] || echo "byte $b changed"
    done
    [ -n "$changed" ] && echo "only the first cluster field changed"
    for f in shell.elf disktest.elf; do
        mcopy -n -i "$OUT/disk-read.bin" "::$f" "$OUT/$f"
    done
    cmp -s "$OUT/shell.elf" programs/shell/build/shell.elf && cmp -s "$OUT/disktest.elf" "$PROGRAM" &&
        echo "shell.elf and disktest.elf read back unchanged"
} > "$OUT/fixture.txt" 2>&1 || true
check "fixture: diskbad.elf is smaller than a cluster"           "$OUT/fixture.txt" "diskbad.elf fits in one cluster" line
check "fixture: its first cluster lies past the end of the image" "$OUT/fixture.txt" "bad cluster is a data cluster past the end of the image file" line
check "fixture: nothing but the first cluster field changed"      "$OUT/fixture.txt" "only the first cluster field changed" line
check "fixture: no other byte changed"                            "$OUT/fixture.txt" "byte " absent
check "fixture: shell.elf and disktest.elf still read back"       "$OUT/fixture.txt" "shell.elf and disktest.elf read back unchanged" line

# Boot it. QEMU logs every sector the IDE model is asked to read. disktest.elf waits for a key before and after the
# failed start (it says so on the log); the keys are sent when it does.
QEMU_FLAGS="${QEMU_FLAGS:-} -d trace:ide_sector_read -D $OUT/ide-trace.log"
qemu_start "$OUT/disk-read.bin" "$OUT"
disk_status=; blank_status=
: > "$OUT/disktest.log"
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "disktest.elf diskbad.elf"
    if wait_log '^# ready disktest$' "$RUN_TIMEOUT" 1; then
        qemu_cmd "sendkey k"
        if wait_log '^# ready disktest$' "$RUN_TIMEOUT" 2; then
            qemu_cmd "sendkey k"
        fi
    fi
    end_program "$RUN_TIMEOUT" && disk_status=$Q_STATUS || true
    cp "$Q_RUN_LOG" "$OUT/disktest.log"
    wait_shell "$RUN_TIMEOUT" && run_program "blank.elf after" "$RUN_TIMEOUT" && blank_status=$Q_STATUS || true
fi
qemu_stop || true
grep -oE "sector=$bad_sector nsectors=[0-9]+" "$OUT/ide-trace.log" > "$OUT/bad-read.txt" 2> /dev/null || true
sed -n 's/^# syscall 7 returned //p' "$OUT/disktest.log" | sed 's/^/result=/' > "$OUT/result.txt"

check "no kernel panic (debug log)"                 "$Q_LOG"            "$Q_PANIC" absent
tap_check "disktest: -EIO from the failed start, a key afterwards" "$OUT/disktest.log"
check_that "disktest.elf exited with status 0"      test "$disk_status" = 0
check "the kernel read diskbad.elf's first sector"  "$OUT/bad-read.txt" "sector=$bad_sector nsectors=1" line
check_that "the failed start ran nothing: only disktest.elf ended" \
    test "$(grep -c '^# end ' "$OUT/disktest.log")" = 1
check_that "blank.elf started afterwards (status 0)" test "$blank_status" = 0

check_image_unchanged
finish disk-read
