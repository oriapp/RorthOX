#!/usr/bin/env bash
#
# Waiting for a key through syscall 33 (rorthox_getkey_wait): a task with no key in its queue gives up
# the CPU, the kernel halts when no other task can run, and the next key for its process wakes it
# with the key as the result.
#
# programs/keywait runs as shell.elf, the only task (the shell would poll for keys and keep the CPU
# busy), and writes "# ready keywait" before each step; the test acts on the lines it writes
# (programs/keywait/keywait.c has the steps), never on the screen or on a delay:
#   - a key typed while it sleeps comes back at once when it calls (no other key is sent before
#     the next ready line, so a call that waited anyway would never return);
#   - waiting for a key, the CPU is halted at IRQ_ON_AND_PAUSE + 2 with interrupts on, three times, and
#     the program has got nothing back; the guest-state rendezvous stops at that quiescent point
#     with the task waiting (scripts/tests/lib/guest-state.sh);
#   - 'a' comes back as 0x61 and 'up' as 0x100 (the whole 16-bit value);
#   - the program starts a child that polls keys with syscall 2 and gets the keyboard: the keys go to the
#     child (it writes them), the parent waits on and the rendezvous still passes with the child
#     running; 'q' ends the child, and the next key wakes the parent;
#   - at the end the program sleeps for good: the rendezvous finds nothing to stop at (the task neither
#     polls for keys nor waits for one) and gives up at its timeout.
# The program checks the returned keys and writes them as TAP results; the child exits with status 0.
#
# Env: BOOT_TIMEOUT=60 (to the first ready line)   STEP_TIMEOUT=60 (for every other step)
#      SAMPLE_TRIES=20 (looks at the halted CPU before giving up)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-60}"
SAMPLE_TRIES="${SAMPLE_TRIES:-20}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/halt-state.sh
. ./scripts/tests/lib/guest-state.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/key-wait
PROGRAM=programs/keywait/build/keywait.elf
mkdir -p "$OUT"
rm -rf "$OUT"/*.txt "$OUT"/*.bin
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] && [ -f build/kernelfull.o ] || { echo "key-wait: run 'make all' first" >&2; exit 1; }

# The rendezvous needs the struct offsets, the samples only IRQ_ON_AND_PAUSE: a setup that fails halfway
# leaves the rendezvous out (symbols.txt says missing) and the rest runs.
guest_state_setup "$OUT" || true
[ -n "$SYM_PAUSE" ] || exit 1
PAUSE_RESUME=$(printf '%08x' $((0x$SYM_PAUSE + 2)))

hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
cp bin/os.bin "$OUT/kw.bin"
mattrib -i "$OUT/kw.bin" -r ::shell.elf
mcopy -o -i "$OUT/kw.bin" "$PROGRAM" ::shell.elf
mcopy -i "$OUT/kw.bin" "$PROGRAM" ::keywait.elf

GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"
export Q_LOG_POLL=0.05   # the early key goes in right after the ready line

# halted <name>: stop the VM and look at the CPU; if it is halted keep the sample, else let it run on
# (the stop landed in a handler) and look again, up to SAMPLE_TRIES times. Leaves the VM running.
halted() {
    local try
    for ((try = 1; try <= SAMPLE_TRIES; try++)); do
        qemu_cmd "stop"
        wait_halted "$OUT/$1.txt" 1 > /dev/null
        qemu_cmd "cont"
        grep -qx halted "$OUT/$1.txt" && return 0
        sleep 0.1
    done
    return 1
}

# in_idle <name>: the sample is a halt in the idle loop's hlt (the next instruction after it), interrupts on.
in_idle() {
    grep -qx halted "$OUT/$1.txt" && ! grep -qx 'interrupts off' "$OUT/$1.txt" &&
        grep -qx "eip=$PAUSE_RESUME" "$OUT/$1.txt"
}

# hold_notes: the keys the child wrote, in order, on one line.
hold_notes() { grep -a '^# hold ' "$Q_LOG" | cut -d' ' -f3 | tr '\n' ' ' || true; }

echo "key-wait: boot (keywait.elf as shell.elf)"
QEMU_FLAGS="-gdb unix:$SOCK,server=on,wait=off" qemu_start "$OUT/kw.bin" "$OUT"
rendezvous=0
[ "$(cat "$OUT/symbols.txt")" != found ] || rendezvous=1
# step <ere> [seconds] [n]: wait for the program's next line; once one is missing the rest is skipped.
alive=1
step() {
    [ "$alive" = 1 ] || return 1
    wait_log "$1" "${2:-$STEP_TIMEOUT}" "${3:-1}" || { alive=0; return 1; }
}
# count <name> <ere>: how many log lines match so far, kept in $OUT/<name>.txt.
count() { log_count "$2" > "$OUT/$1.txt"; }

step '^# ready keywait$' "$BOOT_TIMEOUT" 1 && qemu_cmd "sendkey b"
if step '^# ready keywait$' "$STEP_TIMEOUT" 2; then
    echo ready > "$OUT/ready.txt"
    # Waiting: the CPU halts and nothing has come back yet.
    for i in 1 2 3; do halted "idle-$i" || true; done
    count before-key '^# kw (a|up|owner) '
    if [ "$rendezvous" = 1 ]; then
        guest_state "$SOCK" "$OUT/state-wait.txt" wait timeout="$STEP_TIMEOUT" owner=first || true
    fi
    qemu_cmd "sendkey a"
    step '^# kw a ' && qemu_cmd "sendkey up"
    step '^# kw up ' || true
    step '^# ready keywait$' "$STEP_TIMEOUT" 3 || true
    step '^# ready keyhold$' || true
    if [ "$alive" = 1 ] && [ "$rendezvous" = 1 ]; then
        # The child polls and owns the keyboard, the parent waits: the stop is at a task switch.
        guest_state "$SOCK" "$OUT/state-child.txt" child tasks=2 timeout="$STEP_TIMEOUT" owner=last || true
    fi
    [ "$alive" != 1 ] || qemu_cmd "sendkey x"
    step '^# hold ' && qemu_cmd "sendkey y"
    step '^# hold ' "$STEP_TIMEOUT" 2 && qemu_cmd "sendkey q"
    if step '^# end ([^ ]*/)?keywait[.]elf$'; then
        count before-z '^# kw owner '
        qemu_cmd "sendkey z"
    fi
    step '^# kw owner ' && step '^1[.][.]4$'
    # The program sleeps on now: neither polling nor waiting for a key, so there is nothing to stop at.
    if [ "$alive" = 1 ] && [ "$rendezvous" = 1 ]; then
        guest_state "$SOCK" "$OUT/state-asleep.txt" asleep timeout=2 || true
    fi
fi
qemu_stop || true
[ "$hash_before" = "$(sha256sum bin/os.bin | cut -d' ' -f1)" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"

check "ready after a key typed in advance, with no other key (it came back at once)" "$OUT/ready.txt" ready line
check_that "waiting for a key: halted in the idle loop with interrupts on (look 1)" in_idle idle-1
check_that "waiting for a key: halted in the idle loop with interrupts on (look 2)" in_idle idle-2
check_that "waiting for a key: halted in the idle loop with interrupts on (look 3)" in_idle idle-3
check_that "nothing came back from the wait before the key was typed" test "$(cat "$OUT/before-key.txt" 2> /dev/null)" = 0
if [ "$(cat "$OUT/symbols.txt")" = found ]; then
    check "rendezvous at the idle halt, the task waiting, the kernel's CR3" "$OUT/state-wait.txt" "PASS wait_rendezvous" line
    check "task list and slots consistent while it waits"           "$OUT/state-wait.txt" "PASS wait_list_consistent" line
    check "the waiting task owns the keyboard"                      "$OUT/state-wait.txt" "PASS wait_keyboard_owner" line
    check "rendezvous at a task switch with the child running"      "$OUT/state-child.txt" "PASS child_rendezvous" line
    check "task list consistent with the child running"             "$OUT/state-child.txt" "PASS child_list_consistent" line
    check "the child owns the keyboard, the parent waits"              "$OUT/state-child.txt" "PASS child_keyboard_owner" line
    check "no rendezvous while the only task sleeps (not polling, not waiting)" "$OUT/state-asleep.txt" "FAIL asleep_timeout:" present
else
    check_failed "rendezvous with a task waiting in syscall 33: no kernel symbols for it"
fi
check_that "the child got x, y and q in order, the parent nothing" test "$(hold_notes)" = "0x78 0x79 0x71 "
check_that "no key reached the parent while the child owned the keyboard" test "$(cat "$OUT/before-z.txt" 2> /dev/null)" = 0
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "the program wrote its 4 results" test "$(log_count '^1[.][.]4$')" = 1
tap_check "keys came back whole and in order, as the program reports them" "$Q_LOG"
check_that "the child exited with status 0" test "$(program_status keywait.elf)" = 0
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish key-wait
