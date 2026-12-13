#!/usr/bin/env bash
#
# The debugger tools of make debug, make replay-record and make replay (scripts/debug-qemu.sh)
# against the prebuilt debug image:
#   - debug: QEMU waits at reset with the gdbstub; a software breakpoint at kernel_main, set before
#     the kernel is loaded, stops there (it can't under KVM, so the script must use TCG); after the
#     debugger detaches the image boots to the shell.
#   - record/replay: a recorded boot that runs blank.elf from typed keys replays without keys to the
#     same debug log, and the replay's gdbstub steps backwards.
# The gdbstub is a Unix socket in a directory of this test (DEBUG_GDB), not port 1234.
#
# Needs python3, nm and qemu-img (package qemu-utils). Without qemu-img the test is skipped (exit 77);
# with RORTHOX_REQUIRE_GDB=1 (CI) that is a failure instead. Env: STEP_TIMEOUT=60

set -euo pipefail
cd "$(dirname "$0")/../.."
STEP_TIMEOUT="${STEP_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/debug-launch
rm -rf "$OUT"
mkdir -p "$OUT"
for f in out/debug/bin/os.bin out/debug/bin/kernel.debug; do
    [ -f "$f" ] || { echo "debug-launch: $f not found, run 'make PROFILE=debug all' first" >&2; exit 1; }
done
if ! command -v qemu-img > /dev/null; then
    if [ "${RORTHOX_REQUIRE_GDB:-0}" = 1 ]; then
        echo "FAIL debug-launch: qemu-img not found (RORTHOX_REQUIRE_GDB=1)" >&2
        exit 1
    fi
    echo "SKIP debug-launch: qemu-img not found (package qemu-utils)"
    exit 77
fi
for tool in python3 nm; do
    command -v "$tool" > /dev/null || { echo "debug-launch: $tool not found" >&2; exit 1; }
done
kernel_main=$(nm out/debug/bin/kernel.debug | awk '$3 == "kernel_main" { print $1 }')
[ -n "$kernel_main" ] || { echo "debug-launch: no kernel_main in out/debug/bin/kernel.debug" >&2; exit 1; }

GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
D_PID=
cleanup() {
    if [ -n "$D_PID" ]; then kill "$D_PID" 2> /dev/null || :; wait "$D_PID" 2> /dev/null || :; fi
    rm -rf "$GDB_DIR"
}
trap cleanup EXIT
trap 'exit 1' TERM INT

# debug_start <mode> <dir> [QEMU flags]: scripts/debug-qemu.sh in the background on a copy of the image.
debug_start() {
    local mode=$1 dir=$2
    shift 2
    mkdir -p "$dir"
    rm -f "$GDB_DIR/gdb"
    DEBUG_GDB="unix:$GDB_DIR/gdb,server=on,wait=off" DEBUG_IMAGE="$OUT/os.bin" DEBUG_OUT="$dir" \
        timeout "$QEMU_TIMEOUT" scripts/debug-qemu.sh $mode -display none "$@" \
        < /dev/null > "$dir/serial.log" 2> "$dir/stderr.log" &
    D_PID=$!
}

# debug_wait <file> <ere> <seconds>: until a line of <file> matches, or QEMU is gone.
debug_wait() {
    local deadline=$((SECONDS + $3))
    until grep -Eq "$2" "$1" 2> /dev/null; do
        ((SECONDS < deadline)) && kill -0 "$D_PID" 2> /dev/null || return 1
        sleep 0.1
    done
}

# debug_end <seconds> <status file>: wait for QEMU to end by itself, else stop it.
debug_end() {
    local deadline=$((SECONDS + $1)) status=0
    while kill -0 "$D_PID" 2> /dev/null && ((SECONDS < deadline)); do sleep 0.1; done
    kill "$D_PID" 2> /dev/null && echo "killed" > "$2" || echo "ended" > "$2"
    wait "$D_PID" || status=$?
    echo "exit=$status" >> "$2"
    D_PID=
}

cp out/debug/bin/os.bin "$OUT/os.bin"

echo "debug-launch: debug-qemu.sh waits for gdb"
debug_start "" "$OUT/debug"
if python3 -B scripts/tests/lib/debug_launch.py boot "$GDB_DIR/gdb" "$kernel_main" "$OUT/debug/rsp-result.txt" \
    > "$OUT/debug/rsp.log" 2>&1; then status=0; else status=$?; fi
sed 's/^/  /' "$OUT/debug/rsp.log"
echo "exit=$status" > "$OUT/debug/rsp-status.txt"
debug_wait "$OUT/debug/debugcon.log" '^# ready shell$' "$STEP_TIMEOUT" || :
kill "$D_PID" 2> /dev/null || :
wait "$D_PID" 2> /dev/null || :
D_PID=
check "debugger session finished without errors"      "$OUT/debug/rsp-status.txt" "exit=0" line
check "QEMU waits at the reset vector"                "$OUT/debug/rsp-result.txt" "PASS stopped_at_reset" line
check "QEMU runs under TCG"                           "$OUT/debug/rsp-result.txt" "PASS tcg" line
check "software breakpoint at kernel_main hit"        "$OUT/debug/rsp-result.txt" "PASS breakpoint_hit" line
check "after detach the shell is ready (debugcon file)" "$OUT/debug/debugcon.log" "# ready shell" line

echo "debug-launch: record a boot that runs blank.elf, then replay it"
RR="$OUT/rr"
debug_start --record "$RR" -monitor "unix:$GDB_DIR/monitor,server=on,wait=off"
if debug_wait "$RR/replay/debugcon-record.log" '^# ready shell$' "$STEP_TIMEOUT"; then
    python3 -B scripts/tests/lib/debug_launch.py keys "$GDB_DIR/monitor" "blank.elf replayed" || :
    debug_wait "$RR/replay/debugcon-record.log" '^# end 0:/blank.elf$' "$STEP_TIMEOUT" || :
fi
# TERM ends the recording cleanly: QEMU writes the shutdown into it.
kill "$D_PID" 2> /dev/null || :
debug_end 10 "$RR/record-status.txt"
check "the recording ran blank.elf"                   "$RR/replay/debugcon-record.log" "# end 0:/blank.elf" line

debug_start --replay "$RR"
if python3 -B scripts/tests/lib/debug_launch.py replay "$GDB_DIR/gdb" "$RR/rsp-result.txt" \
    > "$RR/rsp.log" 2>&1; then status=0; else status=$?; fi
sed 's/^/  /' "$RR/rsp.log"
echo "exit=$status" > "$RR/rsp-status.txt"
debug_end "$STEP_TIMEOUT" "$RR/replay-status.txt"
check "replay debugger session finished without errors" "$RR/rsp-status.txt" "exit=0" line
check "the replay's gdbstub offers reverse steps"     "$RR/rsp-result.txt" "PASS reverse_offered" line
check "one step back lands on the earlier instruction" "$RR/rsp-result.txt" "PASS reverse_step" line
check "the replay ended by itself"                    "$RR/replay-status.txt" "ended" line
check_that "the replay wrote the recording's debug log" \
    cmp -s "$RR/replay/debugcon-record.log" "$RR/replay/debugcon-replay.log"
tap_end debug-launch
