#!/usr/bin/env bash
#
# A CPU exception in a user program must end only that program (it never resumes), and the shell
# must keep working.
#
# Each case boots a fresh copy of bin/os.bin with programs/faulttest added as fault.elf (the
# FAT16 driver has no long names), with QEMU's gdbstub on a Unix socket. bin/os.bin must not change.
#   ud2    #UD, no error code             int3   #BP, a trap (must not resume after the int3)
#   cli    #GP, error code 0              pf     #PF on a freed page, error 4, CR2 = the pointer
#   int14  software "int 14" from ring 3: the gate is DPL 0, so #GP with error 0x72
#   int18  software "int 18" from ring 3: the #MC gate is DPL 0, so #GP with error 0x92 (18*8+2)
#   in     "in al, 0x80" and "out 0x80, al" from ring 3: IOPL is 0 and the TSS has no I/O
#   out    permission bitmap, so #GP with error 0 (not in the default cases: tss-io.sh runs them)
#   in21 out20 inffff   the same for "in al, 0x21", "out 0x20, al" and "in al, dx" with dx 0xffff
#          (tss-io.sh too)
# fault.elf writes "# ready faulttest" and waits for a key. scripts/tests/lib/exceptions.py catch
# then breaks at the exception stubs and the test sends the key. It checks the CPU's frame at the
# stub, the frame interrupt_handler gets and that process_terminate gets the faulting task's process
# (the hardware side). What the user sees is on the debug log: exactly one "# fault <vector>" line
# for the case's vector, then the "# end" of fault.elf, no exit status (it never got that far) and
# no "not ok" (the program reports one if it survives the fault). Then "blank.elf recover" must run
# from the same shell (status 0), and the kernel heap must be back where it was (the shell's command
# nodes included): the blocks the program had are free again.
# Last case, owner: "fault.elf parent" starts "fault.elf child", which owns the keyboard, and then
# faults itself. The parent's "# end" comes while the child waits (it has not reported a result
# yet), then the child must get its key (a result), exit with status 0, and the shell must start
# blank.elf again.
# A fault must not make the kernel start a second shell: there is one "# ready shell" for the boot
# and one for each command typed.
#
# Needs python3. Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)  STEP_TIMEOUT=20 (each step after)
#      EXCEPTION_CASES="ud2 int3 cli pf int14 int18 owner"
#      EXCEPTIONS_NAME=exceptions (test name and output directory name)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-20}"
CASES="${EXCEPTION_CASES:-ud2 int3 cli pf int14 int18 owner}"
NAME="${EXCEPTIONS_NAME:-exceptions}"
# The name becomes a directory that is removed and made again: keep it one plain path component.
[[ $NAME =~ ^[a-z0-9-]+$ ]] || { echo "EXCEPTIONS_NAME must match ^[a-z0-9-]+\$" >&2; exit 2; }
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/$NAME
PROGRAM=programs/faulttest/build/faulttest.elf
rm -rf "$OUT"
mkdir -p "$OUT"
command -v python3 > /dev/null || { echo "$NAME: python3 not found" >&2; exit 1; }
[ -f "$PROGRAM" ] || { echo "$NAME: $PROGRAM not found, run 'make all' first" >&2; exit 1; }

# The vector the kernel reports for each case (the one the CPU raised: software "int 14" and "int 18" from ring 3 give #GP).
vector_of() {
    case "$1" in
        ud2) echo 6 ;;
        int3) echo 3 ;;
        pf) echo 14 ;;
        *) echo 13 ;;
    esac
}

# The kernel heap table: one byte per block, 0 = free. The geometry is in the kernel's own config header.
config_value() {
    awk -v key="$1" '$1 == "#define" && $2 == key { print $3 }' kernel/config.h
}
table_address=$(config_value RORTHOX_HEAP_TABLE_ADDRESS)
table_bytes=$(( $(config_value RORTHOX_HEAP_SIZE_BYTES) / $(config_value RORTHOX_HEAP_BLOCK_SIZE) ))
# Blocks kept for good: none. The user library frees the shell's command nodes after each command.
KEPT=0

# free_blocks: number of free heap blocks, read twice with the guest stopped until two reads agree.
free_blocks() {
    local i n last=
    for ((i = 0; i < 20; i++)); do
        rm -f "$Q_OUT/heap.bin"
        qemu_cmd "stop"
        qemu_cmd "pmemsave $table_address $table_bytes \"$Q_OUT/heap.bin\""
        qemu_cmd "cont"
        wait_file "$Q_OUT/heap.bin" "$table_bytes" || return 1
        n=$(LC_ALL=C tr -d '\001-\377' < "$Q_OUT/heap.bin" | wc -c)
        [ "$n" = "$last" ] && { echo "$n"; return 0; }
        last=$n
        sleep 0.3
    done
    return 1
}

# key_when_running: send a key once the monitor reports the guest running again. The debugger
# has just continued it, and QEMU drops key presses that arrive while the guest is stopped.
key_when_running() {
    local i seen
    seen=$(grep -a -c 'VM status' "$Q_OUT/monitor.log" || true)
    for ((i = 0; i < 50; i++)); do
        qemu_cmd "info status"
        screen_snapshot      # a monitor round trip: the status line is in monitor.log after it
        # grep reads everything: with -q it could stop early, tail would then die of SIGPIPE and
        # pipefail would turn a match into a failure.
        if grep -a 'VM status' "$Q_OUT/monitor.log" | tail -n +$((seen + 1)) | grep 'VM status: running' > /dev/null; then
            qemu_cmd "sendkey k"
            return 0
        fi
        sleep 0.1
    done
    echo "  the guest did not run again after the debugger continued it"
    return 1
}

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/exceptions.bin"
mcopy -i "$OUT/exceptions.bin" "$PROGRAM" ::fault.elf
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"

# One user fault: boot, launch, arm the debugger, send the key, recover.
run_fault() {
    local c="$1" py before= after= status="not run" recover_status= fault_status=
    D="$OUT/$c"
    mkdir -p "$D"
    echo "$NAME: $c"
    rm -f "$SOCK" "$D/ready"
    QEMU_FLAGS="-gdb unix:$SOCK,server=on,wait=off" qemu_start "$OUT/exceptions.bin" "$D"
    if wait_shell "$BOOT_TIMEOUT" && before=$(free_blocks); then
        start_program "fault.elf $c"
        if wait_ready faulttest 1 "$STEP_TIMEOUT"; then
            python3 -B scripts/tests/lib/exceptions.py catch "$SOCK" build/kernel.map "$D/catch.txt" "$D/ready" "$c" \
                > "$D/catch.log" 2>&1 &
            py=$!
            local i
            for ((i = 0; i < 100; i++)); do [ -f "$D/ready" ] && break; sleep 0.1; done
            # Only key presses that arrive while the guest runs reach it.
            [ -f "$D/ready" ] && { key_when_running || true; }
            if wait "$py"; then status=0; else status=$?; fi
            sed 's/^/  /' "$D/catch.log"
            # fault.elf is gone ("# end"), and the shell gets the keys again.
            if end_program "$STEP_TIMEOUT"; then
                cp "$Q_RUN_LOG" "$D/fault.log"
                fault_status=$Q_STATUS
                run_program "blank.elf recover" "$STEP_TIMEOUT" && recover_status=$Q_STATUS
                wait_shell "$STEP_TIMEOUT" && after=$(free_blocks) || after=
            fi
        fi
    fi
    qemu_stop || true
    echo "exit=$status" > "$D/catch-status.txt"
    echo "faults=$(grep -c '^# fault ' "$D/fault.log" 2> /dev/null || true) first=$(grep -m1 '^# fault ' "$D/fault.log" 2> /dev/null | cut -d' ' -f3 || true) status=${fault_status:-none}" > "$D/fault.txt"
    echo "  free blocks before ${before:-?}, after ${after:-?} ($KEPT may be kept)"

    local r="$D/catch.txt"
    check "$c: debugger session finished without errors"     "$D/catch-status.txt" "exit=0" line
    case "$c" in
        int14 | int18) check "$c: entered the #GP stub (vector 13)"  "$r" "PASS stub_vector" line ;;
        *)     check "$c: entered the expected exception stub"         "$r" "PASS stub_vector" line ;;
    esac
    case "$c" in
        cli | pf | int14 | int18 | in | out | in21 | out20 | inffff) check "$c: CPU error code as expected"     "$r" "PASS cpu_error_code" line ;;
    esac
    [ "$c" = pf ] && check "$c: CR2 is the freed pointer"             "$r" "PASS cpu_cr2" line
    [ "$c" = inffff ] && check "$c: DX held port 0xffff at the fault"   "$r" "PASS io_port" line
    check "$c: fault came from ring 3"                              "$r" "PASS cpu_ring3" line
    check "$c: at the fault.elf instruction for this case"          "$r" "PASS faulting_instruction" line
    check "$c: interrupt_handler got the right vector and frame"    "$r" "PASS handler_frame" line
    check "$c: process_terminate on the faulting task's process"    "$r" "PASS process_terminated" line
    check "$c: one \"# fault\" line, for vector $(vector_of "$c"), and no exit status" "$D/fault.txt" "faults=1 first=$(vector_of "$c") status=none" line
    check "$c: fault.elf was not resumed (no failed result)"        "$D/fault.log" "not ok" absent
    check_that "$c: blank.elf ran from the shell afterwards (status 0)" test "$recover_status" = 0
    check_that "$c: the heap is back where it was" test -n "$before" -a -n "$after" -a "$((${before:-0} - ${after:-0}))" = "$KEPT"
    # One "# ready shell" for the boot and one per command: the fault didn't make the kernel start a shell again.
    check_that "$c: still the same shell (one ready line per command)" test "$(log_count '^# ready shell$')" = 3
    check "$c: no kernel panic (debug log)"                         "$Q_LOG" "$Q_PANIC" absent
}

# The faulting task is not the keyboard owner: shell -> parent (faults) -> child (owns the keyboard).
run_owner() {
    local before= after= recover_status= child_status=
    D="$OUT/owner"
    mkdir -p "$D"
    echo "$NAME: owner"
    qemu_start "$OUT/exceptions.bin" "$D"
    if wait_shell "$BOOT_TIMEOUT" && before=$(free_blocks); then
        start_program "fault.elf parent"
        # The parent ended and the child waits for its key.
        if end_program "$STEP_TIMEOUT" && wait_log '^# ready child$' "$STEP_TIMEOUT"; then
            run_log
            echo "ends=$(grep -c '^# end ' "$Q_RUN_LOG" || true) faults=$(grep -c '^# fault ' "$Q_RUN_LOG" || true) first=$(grep -m1 '^# fault ' "$Q_RUN_LOG" | cut -d' ' -f3 || true) results=$(grep -c '^ok ' "$Q_RUN_LOG" || true)" > "$D/parent-gone.txt"
            qemu_cmd "sendkey k"
            if end_program "$STEP_TIMEOUT" 2; then
                child_status=$Q_STATUS
                cp "$Q_RUN_LOG" "$D/fault.log"
                run_program "blank.elf recover" "$STEP_TIMEOUT" && recover_status=$Q_STATUS
                wait_shell "$STEP_TIMEOUT" && after=$(free_blocks) || after=
            fi
        fi
    fi
    qemu_stop || true
    echo "  free blocks before ${before:-?}, after ${after:-?} ($KEPT may be kept)"

    check "owner: the parent faulted once (vector 6, #UD) and ended while the child waited, with no result yet" "$D/parent-gone.txt" "ends=1 faults=1 first=$(vector_of ud2) results=0" line
    check "owner: the parent was not resumed (no failed result)"    "$D/fault.log" "not ok" absent
    check_that "owner: the child still owned the keyboard: it got its key and exited with status 0" test "$child_status" = 0
    tap_check "owner: the child's result" "$D/fault.log"
    check_that "owner: blank.elf ran from the shell afterwards (status 0)" test "$recover_status" = 0
    check_that "owner: the heap is back where it was" test -n "$before" -a -n "$after" -a "$((${before:-0} - ${after:-0}))" = "$KEPT"
    check_that "owner: still the same shell (one ready line per command)" test "$(log_count '^# ready shell$')" = 3
    check "owner: no kernel panic (debug log)"                      "$Q_LOG" "$Q_PANIC" absent
}

for c in $CASES; do
    case "$c" in
        owner) run_owner ;;
        *) run_fault "$c" ;;
    esac
done

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish "$NAME"
