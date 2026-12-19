#!/usr/bin/env bash
#
# A disk transfer on a host where the CPU, not the drive, is the slow side (nested KVM: every port
# access is a VM exit, so each sector costs the guest more time than the drive needs). The test boot
# word ata_slow=<n> imitates that: every ATA pause also spins n thousand TSC cycles, so each block is
# ready by the time the driver looks for it. Then the PIT must keep counting through a load and the
# other tasks must keep running, and every data block must still be one wait for IRQ 14, so the
# direct switch of disk-concurrency means the same thing here as on a slow drive.
#
# One boot of bin/kernel.bin through QEMU's Multiboot loader with "ata_slow=1500", the drive throttled
# to 2 MiB/s, and a 1 MiB program file. programs/diskconc runs the cases (its results are TAP lines and
# notes on the debug log, the programs' exit statuses are the kernel's "# exit" lines):
#   alone:   the load with no other task
#   ticker:  a task that sleeps in a loop while another starts the load
#   spin:    a task that never sleeps while another starts the load
# The kernel's counters of the disk wait (ata_test_counts, a test-build struct read from outside like in
# disk-concurrency.sh): INTRQ waits that blocked, those whose block was there when the task blocked,
# waiters IRQ 14 woke, and those it resumed straight from ring 3.
# Checks:
#  - the hook is on: most INTRQ waits found their block ready (the CPU was the slow side)
#  - alone: IRQ 14 woke the waiter for at least half of the sectors (a transfer that finds its blocks ready
#    skips the wait: a few wakes) and almost none of those wakes was a switch from ring 3
#  - ticker: its longest gap between two wake-ups is a small part of the load, and the load took a while
#  - spin: the same number of wakes, nearly all of them switches straight from the spinner
#  - the PIT counted through the alone load: at least half of the ticks that 1 MiB at 2 MiB/s takes. That
#    is a weak bound (the loads here are CPU-bound and take several times that); it separates the bug
#    (a few ticks) from the fix (hundreds)
#  - every program ended with status 0, no kernel panic, bin/os.bin unchanged.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120 (for each case)   ATA_SLOW=1500

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
ATA_SLOW="${ATA_SLOW:-1500}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/kernel-symbols.sh
. ./scripts/tests/lib/diskconc.sh

PROGRAM=programs/diskconc/build/diskconc.elf
OUT=${RORTHOX_TEST_ROOT:-build/tests}/disk-slow-io
FILE_BYTES=$((1024 * 1024))
THROTTLE=$((2 * 1024 * 1024))
MIN_TICKS=$((FILE_BYTES * 100 / THROTTLE / 2)) # half the ticks the drive alone needs
SPAN=300         # ticks the ticker runs
SPIN_LIMIT=$((RUN_TIMEOUT * 100))
MIN_LOAD=20      # ticks the load must take, else it proves nothing
MIN_WAKES=$((FILE_BYTES / 512 / 2)) # waiters IRQ 14 must wake: half of the file's sectors
MIN_READY_PERCENT=50 # of the INTRQ waits that must have found their block ready for the hook to count as on
MIN_DIRECT_PERCENT=90
MAX_ALONE_PERCENT=5
mkdir -p "$OUT"
rm -f "$OUT"/*.txt "$OUT"/*.bin "$OUT"/*.elf "$OUT"/*.log
for f in bin/os.bin bin/kernel.bin "$PROGRAM" build/kernelfull.o; do
    [ -f "$f" ] || { echo "disk-slow-io: $f not found, run 'make all' first" >&2; exit 1; }
done
kernel_link_or_stop "$OUT" disk-slow-io ata_test_counts || exit 1
ATA_ADDR=$(i686-elf-nm "$OUT/kernel.elf" | awk '$3 == "ata_test_counts" { print "0x" $1 }') || true
[ -n "${ATA_ADDR:-}" ] || { echo "disk-slow-io: setup failed: ata_test_counts not in the kernel (a test build is needed)" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

IMG="$OUT/disk.bin"
cp bin/os.bin "$IMG"
mcopy -o -i "$IMG" "$PROGRAM" ::diskconc.elf
cp "$PROGRAM" "$OUT/mid.elf"
truncate -s "$FILE_BYTES" "$OUT/mid.elf"
mcopy -o -i "$IMG" "$OUT/mid.elf" ::mid.elf
rm -f "$OUT/mid.elf"

BIGS=0
alive=1
echo "disk-slow-io: boot with ata_slow=$ATA_SLOW, a 2 MiB/s drive"
Q_KERNEL=bin/kernel.bin Q_APPEND="ata_slow=$ATA_SLOW" Q_DRIVE_OPTS="throttling.bps-read=$THROTTLE" qemu_start "$IMG" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    c_start=$(ata_counts 5)
    step alone 1 "diskconc.elf load mid.elf quit" || true
    c_alone=$(ata_counts 5)
    step ticker 2 "diskconc.elf ticker $SPAN mid.elf" || true
    MARK='^# spin begin [0-9]+$' step spin 2 "diskconc.elf spin $SPIN_LIMIT mid.elf" || true
    c_after=$(ata_counts 5)
else
    check_failed "the shell became ready"
    alive=0
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "every case ran to the end of its programs" test "$alive" = 1
for t in alone ticker spin; do [ -f "$OUT/$t.log" ] || : > "$OUT/$t.log"; done

# The counters' growth per case: 1 wakes, 2 direct, 3 waits, 4 ready, 5 yields.
none="-1 -1 -1 -1 -1"
alone_wakes=$(delta 1 "${c_start:-$none}" "${c_alone:-$none}")
alone_direct=$(delta 2 "${c_start:-$none}" "${c_alone:-$none}")
alone_waits=$(delta 3 "${c_start:-$none}" "${c_alone:-$none}")
alone_ready=$(delta 4 "${c_start:-$none}" "${c_alone:-$none}")
alone_yields=$(delta 5 "${c_start:-$none}" "${c_alone:-$none}")
spin_wakes=$(delta 1 "${c_mark:-$none}" "${c_after:-$none}")
spin_direct=$(delta 2 "${c_mark:-$none}" "${c_after:-$none}")
alone=$(note "$OUT/alone.log" 'load ticks')
loaded=$(note "$OUT/ticker.log" 'load ticks')
gap=$(note "$OUT/ticker.log" 'ticker gap')
spinning=$(note "$OUT/spin.log" 'load ticks')
echo "  load alone ${alone:-?} ticks; with the ticker ${loaded:-?} (its longest gap ${gap:-?}); with the spinner ${spinning:-?}"
echo "  INTRQ waits alone: $alone_waits, ready at once: $alone_ready; waiters woken (from ring 3): alone $alone_wakes ($alone_direct), with the spinner $spin_wakes ($spin_direct)"

cpu_was_slow() { [ "${alone_waits:--1}" -ge "$MIN_WAKES" ] && [ $((alone_ready * 100)) -ge $((alone_waits * MIN_READY_PERCENT)) ]; }
check_that "the hook made the CPU the slow side: most INTRQ waits found their block ready" cpu_was_slow
alone_idle() { [ "${alone_wakes:--1}" -ge "$MIN_WAKES" ] && [ $((alone_direct * 100)) -le $((alone_wakes * MAX_ALONE_PERCENT)) ]; }
check_that "alone: IRQ 14 woke the loader for at least half the sectors, almost never by a switch from ring 3" alone_idle
check_that "alone: the PIT counted through the load" test "${alone:-0}" -ge "$MIN_TICKS"
yielded() { [ "${alone_yields:--1}" -ge "$MIN_TICKS" ]; }
check_that "alone: the load gave the other tasks a turn for the ticks it used" yielded
tap_check "ticker: its program's results" "$OUT/ticker.log"
limit=$(( ${loaded:-0} / 4 > 5 ? ${loaded:-0} / 4 : 5 ))
check_that "ticker: its longest gap is a small part of the load" test "${gap:-9999}" -le "$limit" -a "${loaded:-0}" -ge "$MIN_LOAD"
tap_check "spin: its program's results" "$OUT/spin.log"
straight_from_spinner() { [ "${spin_wakes:--1}" -ge "$MIN_WAKES" ] && [ $((spin_direct * 100)) -ge $((spin_wakes * MIN_DIRECT_PERCENT)) ]; }
check_that "spin: IRQ 14 woke the loader for at least half the sectors, nearly always by a switch from the spinner" straight_from_spinner
all_end_clean() { exits "$OUT/alone.log" 2 0 && exits "$OUT/ticker.log" 3 0 && exits "$OUT/spin.log" 3 0; }
check_that "the programs ended with status 0" all_end_clean
check_that "bin/os.bin not changed by the test" test "$hash_before" = "$(sha256sum bin/os.bin | cut -d' ' -f1)"
finish disk-slow-io
