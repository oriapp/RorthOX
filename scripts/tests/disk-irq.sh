#!/usr/bin/env bash
#
# The disk is driven by IRQ 14: the kernel halts the CPU while it waits for the drive, the timer
# keeps running inside a long disk call, and a failing drive gives -EIO and nothing worse.
#
# Boot 1 (a throttled drive, so that a read takes a known time whatever the host speed):
#  - programs/diskirq writes a file in 4 KiB calls and reads it back; the file on the image must
#    match the pattern byte for byte (mtools) and fsck.fat -n must find nothing.
#  - programs/diskirq starts a program file of 4 MiB (blank.elf padded with zeroes: the kernel reads
#    the whole file with one fread, 8192 sectors) with syscall 7. The drive is limited to 2 MiB/s, so
#    the load takes about 2 s. The program counts ticks (syscall 19) and IRQ 14 (syscall 34) around
#    the call (the kernel switches to the new program inside it; this program goes on once the load is
#    done): the timer must have run for at least 30 ticks inside it (with the interrupts off in
#    the kernel at most one tick got through) and IRQ 14's counter must have grown by at least 10 (one
#    request left over from the boot is not the disk working). While the load
#    runs the test stops the VM and looks at the CPU (scripts/tests/lib/halt-state.sh): a sample taken
#    inside the call must show it halted after the hlt in IRQ_ON_AND_PAUSE, with interrupts on.
# Boot 2 (QEMU's blkdebug fails one read of a file's first sector and one write, once each): reading
# that file returns -EIO and another file reads correctly afterwards; the first write fails with -EIO
# and a file still reads correctly after it. Each failed command leaves a warning or error line from the
# ata subsystem in the kernel log. The kernel must not panic.
#
# Env: BOOT_TIMEOUT=60 (to the shell)   RUN_TIMEOUT=60 (for each program)   SAMPLE_TRIES=60

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
SAMPLE_TRIES="${SAMPLE_TRIES:-60}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/halt-state.sh
. ./scripts/tests/lib/kernel-symbols.sh
. ./scripts/tests/lib/fsck-fat.sh

PROGRAM=programs/diskirq/build/diskirq.elf
BLANK_ELF=programs/blank/build/blank.elf
BIG_BYTES=$((4 * 1024 * 1024))
THROTTLE=$((2 * 1024 * 1024))
MIN_TICKS=30
MIN_IRQS=10
WRITE_KIB=512
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
host_begin disk-irq "$PROGRAM" "$BLANK_ELF" build/kernelfull.o
rm -f "$OUT"/*.bin "$OUT"/*.elf "$OUT"/*.cfg

# pattern <bytes> <file>: the bytes programs/diskirq's pattern() gives, from 0.
pattern() {
    python3 -c 'import sys; sys.stdout.buffer.write(bytes((i * 131 + (i >> 8) * 7 + 3) & 255 for i in range(int(sys.argv[1]))))' "$1" > "$2"
}

echo "disk-irq: kernel symbols"
kernel_link_or_stop "$OUT" disk-irq IRQ_ON_AND_PAUSE || exit 1
PAUSE_RESUME=$(printf '%08x' $((0x$SYM_PAUSE + 2)))

# ---- boot 1: file write, then the program load on a throttled drive ----
IMG="$OUT/irq.bin"
cp bin/os.bin "$IMG"
mcopy -o -i "$IMG" "$PROGRAM" ::diskirq.elf
cp "$BLANK_ELF" "$OUT/big.elf"
truncate -s "$BIG_BYTES" "$OUT/big.elf"
mcopy -o -i "$IMG" "$OUT/big.elf" ::big.elf
rm -f "$OUT/big.elf"

echo "disk-irq: boot 1, a 2 MiB/s drive"
Q_DRIVE_OPTS="throttling.bps-read=$THROTTLE"
qemu_start "$IMG" "$OUT"
unset Q_DRIVE_OPTS
wrote=none
loaded=none
samples=0
if wait_shell "$BOOT_TIMEOUT"; then
    if run_program "diskirq.elf write written.bin $WRITE_KIB" "$RUN_TIMEOUT"; then
        wrote="${Q_STATUS:-none}"
        tap_check "write mode: its results" "${Q_RUN_LOG:-/dev/null}"
    else
        check_failed "write mode ran to its end"
    fi
    if wait_shell "$RUN_TIMEOUT"; then
        start_program "diskirq.elf load big.elf $MIN_TICKS $MIN_IRQS"
        if Q_LOG_POLL=0.02 wait_log '^# load starts 1$' "$RUN_TIMEOUT"; then
            # Samples taken while the call is still running (no result line after the sample).
            for ((i = 1; i <= SAMPLE_TRIES && samples < 3; i++)); do
                [ "$(log_count '^# load ticks ')" = 0 ] || break
                if idle "load-$i" && [ "$(log_count '^# load ticks ')" = 0 ]; then
                    samples=$((samples + 1))
                    cp "$OUT/load-$i.txt" "$OUT/kept-$samples.txt"
                fi
            done
        fi
        end_program "$RUN_TIMEOUT" || true
        loaded="${Q_STATUS:-none}"
        tap_check "load mode: its results" "${Q_RUN_LOG:-/dev/null}"
    else
        check_failed "the shell was ready for the load"
    fi
else
    check_failed "boot 1: the shell became ready"
fi
qemu_stop || true
cp "$Q_LOG" "$OUT/boot1-debugcon.log"
check "no kernel panic (boot 1, debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "diskirq write mode ended with status 0" test "$wrote" = 0
check_that "diskirq load mode ended with status 0" test "$loaded" = 0
kept_idle() { [ -f "$OUT/kept-1.txt" ] && in_idle kept-1; }
check_that "a sample taken during the load shows the CPU halted in the disk wait, interrupts on" kept_idle

pattern $((WRITE_KIB * 1024)) "$OUT/expect-written.bin"
mcopy -n -i "$IMG" ::WRITTEN.BIN "$OUT/got-written.bin" 2> /dev/null || : > "$OUT/got-written.bin"
check_that "mtools: WRITTEN.BIN holds the bytes the program wrote" cmp -s "$OUT/got-written.bin" "$OUT/expect-written.bin"
CLUSTERS=$(python3 -B scripts/tests/lib/fat-random-tree.py clusters "$IMG")
fsck_clean "fsck.fat: the image after the writes is clean" "$IMG" "$CLUSTERS" "$OUT/fsck-written.log"

# ---- boot 2: one failing read and one failing write (blkdebug) ----
IMG2="$OUT/ioerr.bin"
cp bin/os.bin "$IMG2"
mcopy -o -i "$IMG2" "$PROGRAM" ::diskirq.elf
pattern 16384 "$OUT/victim.bin"
pattern 16384 "$OUT/other.bin"
mcopy -o -i "$IMG2" "$OUT/victim.bin" ::VICTIM.BIN
mcopy -o -i "$IMG2" "$OUT/other.bin" ::OTHER.BIN
rm -f "$OUT/victim.bin" "$OUT/other.bin"
eval "$($FATIMG info "$IMG2" | sed 's/^/geo_/')"
eval "$($FATIMG entry "$IMG2" VICTIM.BIN | sed 's/^/ent_/')"
SECTOR=$((geo_data_sector + (ent_first_cluster - 2) * geo_sectors_per_cluster))
cat > "$OUT/blkdebug.cfg" << EOF
[inject-error]
event = "read_aio"
iotype = "read"
errno = "5"
sector = "$SECTOR"
once = "on"

[inject-error]
event = "write_aio"
iotype = "write"
errno = "5"
once = "on"
EOF

echo "disk-irq: boot 2, a read and a write that fail (sector $SECTOR)"
Q_DRIVE_FILE="blkdebug:$OUT/blkdebug.cfg:$IMG2"
qemu_start "$IMG2" "$OUT"
unset Q_DRIVE_FILE
rd=none
wr=none
if wait_shell "$BOOT_TIMEOUT"; then
    if run_program "diskirq.elf readerr victim.bin other.bin" "$RUN_TIMEOUT"; then
        rd="${Q_STATUS:-none}"
        tap_check "readerr mode: its results" "${Q_RUN_LOG:-/dev/null}"
    else
        check_failed "readerr mode ran to its end"
    fi
    if wait_shell "$RUN_TIMEOUT" && run_program "diskirq.elf writeerr failed.bin other.bin" "$RUN_TIMEOUT"; then
        wr="${Q_STATUS:-none}"
        tap_check "writeerr mode: its results" "${Q_RUN_LOG:-/dev/null}"
    else
        check_failed "the shell was ready for writeerr, and it ran to its end"
    fi
else
    check_failed "boot 2: the shell became ready"
fi
qemu_stop || true
check "no kernel panic (boot 2, debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "diskirq readerr mode ended with status 0" test "$rd" = 0
check_that "diskirq writeerr mode ended with status 0" test "$wr" = 0
# One error or warning line from the ata subsystem for each failed command (the level and the subsystem only).
ata_lines=$(klog_lines "$Q_LOG" | grep -c '^[EW] \[[0-9]*\] ata: ' || true)
check_that "the failed read and the failed write each logged a warning or error from the ata subsystem" test "${ata_lines:-0}" -ge 2
host_end
