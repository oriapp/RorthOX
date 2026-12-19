#!/usr/bin/env bash
#
# Tasks keep running while one of them waits for the disk, and the file system is used by one
# task at a time: the filesystem lock and the blocking disk wait.
#
# One boot, the drive throttled (2 MiB/s, so that a 4 MiB program file takes about 2 s to read
# whatever the host speed). programs/diskconc runs these cases; its results are TAP lines and
# notes on the debug log, the programs' exit statuses are the kernel's "# exit" lines:
#  ticker:   a task that sleeps 20 ms in a loop while another starts the 4 MiB program: its longest
#            gap between two wake-ups stays small against the time the load took.
#  busy:     a 1 MiB load while a task runs in ring 3 without ever sleeping, for as long as the load
#            lasts: the disk interrupt resumes the loader at once, straight from that task, on nearly
#            every wake (two counters of the kernel, read from outside: waiters woken, and those
#            resumed from ring 3). Control: with no other task, almost none of the wakes are. No
#            time is compared: how long the load takes depends on how much host CPU QEMU gets, and
#            a throttled drive catches up a late wake-up.
#  writers:  two tasks write and read back 256 KiB files at the same time: both files are right on
#            the image (mtools, fsck.fat -n), and the writers take turns: no single call waits for
#            the other's whole loop (the lock is handed on, not grabbed again).
#  loaders:  while one task loads the 4 MiB program, another starts small programs 20 times: every
#            start succeeds and every program ends (two loads at once would pick the same process
#            slot), and afterwards the process table has all its slots free again (the shell and
#            the starter take two, every other slot takes a program that lives at the same time).
#  crashers: programs that end, or fault, with a file open while another task writes a large file
#            (they start while it writes, so they very likely end while it holds the lock):
#            all end, the data they wrote is on the image, no handle stays open (kernel table).
# No kernel panic, bin/os.bin unchanged.
#
# Env: BOOT_TIMEOUT=60 (to the shell)   RUN_TIMEOUT=90 (for each case)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-90}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh
. ./scripts/tests/lib/kernel-symbols.sh

PROGRAM=programs/diskconc/build/diskconc.elf
OUT=${RORTHOX_TEST_ROOT:-build/tests}/disk-concurrency
BIG_BYTES=$((4 * 1024 * 1024))
MID_BYTES=$((1024 * 1024))
THROTTLE=$((2 * 1024 * 1024))
SPAN=300        # ticks the ticker runs
SPIN_LIMIT=$((RUN_TIMEOUT * 100)) # ticks, at most, the spinner runs (it stops when the load has ended; a hang ends the step)
MIN_LOAD=20     # ticks the load must take, else it proves nothing
MIN_WAKES=20    # waits for the disk a load must have, else it proves nothing
MIN_DIRECT_PERCENT=90 # of the loader's wakes that the spinner must have switched to at once
MAX_ALONE_PERCENT=5   # the same, at most, with no other task running
WRITE_KIB=256
LOOPS=20
mkdir -p "$OUT"
rm -f "$OUT"/*.txt "$OUT"/*.bin "$OUT"/*.elf "$OUT"/*.log
for f in bin/os.bin "$PROGRAM" build/kernelfull.o; do
    [ -f "$f" ] || { echo "disk-concurrency: $f not found, run 'make all' first" >&2; exit 1; }
done
# The number of process slots, and where the kernel's table of open files is and how big, from the linked kernel.
kernel_symbols_or_stop "$OUT" disk-concurrency || exit 1
HOLDERS=$((0x$MAX_PROCESSES - 2))
read -r FD_TABLE FD_BYTES < <(i686-elf-nm -S "$OUT/kernel.elf" | awk '$4 == "file_descriptors" { print "0x" $1, "0x" $2 }') || true
[ -n "${FD_BYTES:-}" ] || { echo "disk-concurrency: setup failed: file_descriptors not in the kernel" >&2; exit 1; }
FD_BYTES=$((FD_BYTES))
# The kernel's two counters of the disk interrupt (a test-build static, two uint32_t: waiters it woke, and of those
# the ones it resumed straight from ring 3).
ATA_ADDR=$(i686-elf-nm "$OUT/kernel.elf" | awk '$3 == "ata_test_counts" { print "0x" $1 }') || true
[ -n "${ATA_ADDR:-}" ] || { echo "disk-concurrency: setup failed: ata_test_counts not in the kernel (a test build is needed)" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

IMG="$OUT/disk.bin"
cp bin/os.bin "$IMG"
mcopy -o -i "$IMG" "$PROGRAM" ::diskconc.elf
cp "$PROGRAM" "$OUT/big.elf"
truncate -s "$BIG_BYTES" "$OUT/big.elf"
mcopy -o -i "$IMG" "$OUT/big.elf" ::big.elf
rm -f "$OUT/big.elf"
# A smaller program for the busy case: the spinner keeps the CPU busy for as long as the load lasts, and under host
# load that is long (QEMU's disk threads wait for CPU time), so the case has no more disk work than it needs.
cp "$PROGRAM" "$OUT/mid.elf"
truncate -s "$MID_BYTES" "$OUT/mid.elf"
mcopy -o -i "$IMG" "$OUT/mid.elf" ::mid.elf
rm -f "$OUT/mid.elf"

# pattern <seed> <bytes> <file>: the bytes programs/diskconc's pattern() gives, from 0.
pattern() {
    python3 -c 'import sys; s, n = int(sys.argv[1]), int(sys.argv[2]); sys.stdout.buffer.write(bytes((i * 131 + (i >> 8) * 7 + 3 + s * 17) & 255 for i in range(n)))' "$1" "$2" > "$3"
}
# open_files: how many entries of the kernel's table of open files are in use (no syscall shows it).
open_files() {
    rm -f "$Q_OUT/fd.bin"
    qemu_cmd "pmemsave $FD_TABLE $FD_BYTES \"$Q_OUT/fd.bin\""
    wait_file "$Q_OUT/fd.bin" "$FD_BYTES" || { echo -1; return; }
    od -An -v -tx4 -w4 "$Q_OUT/fd.bin" | awk '$1 != "00000000" { n++ } END { print n + 0 }'
}
# ata_counts: the kernel's two counters read from guest memory, "<wakes> <direct>"; "-1 -1" if the read failed.
ata_counts() {
    rm -f "$Q_OUT/ata.bin"
    qemu_cmd "pmemsave $ATA_ADDR 8 \"$Q_OUT/ata.bin\""
    wait_file "$Q_OUT/ata.bin" 8 || { echo "-1 -1"; return; }
    od -An -v -tu4 -w8 "$Q_OUT/ata.bin" | tr -s ' ' | sed 's/^ //'
}
# note <log> <regex>: the value (last word) of the first note line that matches, nothing if none.
note() { tr -d '\r' < "$1" | grep -aE -- "^# $2 [0-9]+\$" | head -n 1 | awk '{ print $NF }'; }
# exits <log> <count> <faults>: the log holds exactly that many "# exit" lines, all with status 0, and that many faults.
exits() {
    local n bad f
    n=$(kernel_lines exit "$1" | grep -c . || true)
    bad=$(kernel_lines exit "$1" | grep -vc '^# exit 0 ' || true)
    f=$(kernel_lines fault "$1" | grep -c . || true)
    [ "$n" = "$2" ] && [ "$bad" = 0 ] && [ "$f" = "$3" ]
}

BIGS=0
alive=1
# step <tag> <programs ended> <command>: run the command at the shell, wait until that many diskconc.elf have ended
# (a case starts others), and, for a command that starts big.elf or mid.elf, until that has ended too. Log in <tag>.log.
# With MARK set (a regex): once the log has a line that matches, the kernel counters are read into c_mark.
step() {
    local tag="$1" ends="$2" command="$3"
    [ "$alive" = 1 ] || return 1
    wait_shell "$RUN_TIMEOUT" || { alive=0; return 1; }
    start_program "$command"
    if [ -n "${MARK:-}" ]; then wait_log "$MARK" "$RUN_TIMEOUT" && c_mark=$(ata_counts) || alive=0; fi
    end_program "$RUN_TIMEOUT" "$ends" || alive=0
    if [ "$alive" = 1 ] && [[ "$command" == *big.elf* || "$command" == *mid.elf* ]]; then
        BIGS=$((BIGS + 1))
        wait_log '^# end ([^ ]*/)?(big|mid)[.]elf$' "$RUN_TIMEOUT" "$BIGS" || alive=0
        run_log
    fi
    cp "$Q_RUN_LOG" "$OUT/$tag.log"
    [ "$alive" = 1 ]
}

echo "disk-concurrency: boot, a 2 MiB/s drive"
Q_DRIVE_OPTS="throttling.bps-read=$THROTTLE"
qemu_start "$IMG" "$OUT"
unset Q_DRIVE_OPTS
if wait_shell "$BOOT_TIMEOUT"; then
    c_start=$(ata_counts)
    step alone 1 "diskconc.elf load big.elf quit" || true
    c_alone=$(ata_counts)
    step ticker 2 "diskconc.elf ticker $SPAN big.elf" || true

    MARK='^# spin begin [0-9]+$' step busy 2 "diskconc.elf spin $SPIN_LIMIT mid.elf" || true
    c_after=$(ata_counts)
    step writers 2 "diskconc.elf writers a.bin b.bin $WRITE_KIB" || true
    step loaders $((LOOPS + 2)) "diskconc.elf loaders big.elf $LOOPS" || true
    step holders $((HOLDERS + 1)) "diskconc.elf holders $HOLDERS" || true
    step crashers 8 "diskconc.elf crashers $WRITE_KIB" || true
    [ "$alive" = 1 ] && opened=$(open_files) || opened=-1
else
    check_failed "the shell became ready"
    alive=0
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "every case ran to the end of its programs" test "$alive" = 1
for t in alone ticker busy writers loaders holders crashers; do [ -f "$OUT/$t.log" ] || : > "$OUT/$t.log"; done

# ---- ticker and busy ----
alone=$(note "$OUT/alone.log" 'load ticks')
loaded=$(note "$OUT/ticker.log" 'load ticks')
gap=$(note "$OUT/ticker.log" 'ticker gap')
busy=$(note "$OUT/busy.log" 'load ticks')
# delta <field 1 = wakes, 2 = direct> <counters before> <counters after>: the growth in one step (-1 if a read failed).
delta() { local a b; a=$(echo "$2" | cut -d' ' -f"$1"); b=$(echo "$3" | cut -d' ' -f"$1"); [ "${a:--1}" -ge 0 ] && [ "${b:--1}" -ge 0 ] && echo $((b - a)) || echo -1; }
alone_wakes=$(delta 1 "${c_start:--1 -1}" "${c_alone:--1 -1}")
alone_direct=$(delta 2 "${c_start:--1 -1}" "${c_alone:--1 -1}")
busy_wakes=$(delta 1 "${c_mark:--1 -1}" "${c_after:--1 -1}")
busy_direct=$(delta 2 "${c_mark:--1 -1}" "${c_after:--1 -1}")
echo "  load alone ${alone:-?} ticks; with the ticker ${loaded:-?} (its longest gap ${gap:-?}); with the spinner ${busy:-?}"
echo "  waiters woken (resumed from ring 3): alone $alone_wakes ($alone_direct), with the spinner $busy_wakes ($busy_direct)"
tap_check "ticker: its program's results" "$OUT/ticker.log"
check_that "the 4 MiB load takes a while (the cases mean something)" test "${alone:-0}" -ge "$MIN_LOAD"
limit=$(( ${loaded:-0} / 4 > 5 ? ${loaded:-0} / 4 : 5 ))
check_that "ticker: its longest gap is a small part of the load" test "${gap:-9999}" -le "$limit" -a "${loaded:-0}" -ge "$MIN_LOAD"
tap_check "busy: its program's results" "$OUT/busy.log"
# Control: with no other task to run, the disk interrupt finds the loader waiting from the idle loop (ring 0), so almost
# no wake is a switch from ring 3. (Not none: the shell is still in ring 3 for a moment after it started the program.)
alone_idle() { [ "${alone_wakes:--1}" -ge "$MIN_WAKES" ] && [ $((alone_direct * 100)) -le $((alone_wakes * MAX_ALONE_PERCENT)) ]; }
check_that "alone: the loader waited for the disk and almost no wake was a switch from ring 3 (control)" alone_idle
# With a task that is always ready in ring 3 (the spinner runs as long as the load does) every disk interrupt that finds
# a waiter comes in ring 3, and the kernel switches to the waiter at once. Counted over the wakes, not over the interrupts:
# how many interrupts find a waiter depends on how much host CPU QEMU gets.
straight_from_spinner() { [ "${busy_wakes:--1}" -ge "$MIN_WAKES" ] && [ $((busy_direct * 100)) -ge $((busy_wakes * MIN_DIRECT_PERCENT)) ]; }
check_that "busy: nearly every wake of the loader was a switch straight from the spinner" straight_from_spinner
both_end_clean() { exits "$OUT/ticker.log" 3 0 && exits "$OUT/busy.log" 3 0; }
check_that "ticker, busy: the programs ended with status 0" both_end_clean

# ---- writers ----
tap_check "writers: the starter's results" "$OUT/writers.log"
check_that "writers: both ended with status 0 (written, read back, compared)" exits "$OUT/writers.log" 2 0
fair() { # no write call of either writer waited longer than a fraction of the whole loop
    local seed ticks slowest
    for seed in 1 2; do
        ticks=$(note "$OUT/writers.log" "writer $seed ticks")
        slowest=$(note "$OUT/writers.log" "writer $seed slowest")
        [ -n "$ticks" ] && [ -n "$slowest" ] || return 1
        echo "  writer $seed: $ticks ticks, its slowest call $slowest" >&2
        [ "$slowest" -le $((ticks / 4 > 10 ? ticks / 4 : 10)) ] || return 1
    done
}
check_that "writers: they took turns (no call waited for the other's whole loop)" fair

# ---- loaders, holders ----
tap_check "loaders: the starter's results" "$OUT/loaders.log"
check_that "loaders: all $((LOOPS + 3)) programs ended with status 0" exits "$OUT/loaders.log" $((LOOPS + 3)) 0
tap_check "holders: all $HOLDERS programs started, one more was refused" "$OUT/holders.log"
check_that "holders: they all ended with status 0" exits "$OUT/holders.log" $((HOLDERS + 1)) 0

# ---- crashers ----
tap_check "crashers: the starter's results" "$OUT/crashers.log"
check_that "crashers: writer and exiting programs ended with status 0, three programs faulted" exits "$OUT/crashers.log" 5 3
check_that "no file handle stays open after the programs ended (kernel table)" test "${opened:--1}" = 0

# ---- the disk ----
same() { # <name> <seed> <bytes>
    pattern "$2" "$3" "$OUT/expect.bin"
    mcopy -n -i "$IMG" "::$1" "$OUT/got.bin" 2> /dev/null || : > "$OUT/got.bin"
    cmp -s "$OUT/got.bin" "$OUT/expect.bin"
}
check_that "mtools: A.BIN holds what the first writer wrote" same A.BIN 1 $((WRITE_KIB * 1024))
check_that "mtools: B.BIN holds what the second writer wrote" same B.BIN 2 $((WRITE_KIB * 1024))
check_that "mtools: W.BIN holds what the writer wrote while others ended" same W.BIN 3 $((WRITE_KIB * 1024))
done_all() { local i; for i in 0 1 2; do same "X$i.BIN" 4 8192 && same "F$i.BIN" 5 8192 || return 1; done; }
check_that "mtools: the files of the programs that ended or faulted hold their 8 KiB" done_all
CLUSTERS=$(python3 -B scripts/tests/lib/fat-random-tree.py clusters "$IMG")
fsck_clean "fsck.fat: the image after everything is clean" "$IMG" "$CLUSTERS" "$OUT/fsck.log"
check_that "bin/os.bin not changed by the test" test "$hash_before" = "$(sha256sum bin/os.bin | cut -d' ' -f1)"
finish disk-concurrency
