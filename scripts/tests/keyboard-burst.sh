#!/usr/bin/env bash
# A release/make/release backlog must not lose the make to a discarded port-0x60 read.
# Two fresh boots prove both a period inside the filename and Enter submitting the command: the
# command is "taptest.elf args burst", and the program writes its arguments to the debug log. The
# command only runs, with "burst" as its last argument, if every key of it arrived.
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"

OUT="$(realpath -m "${RORTHOX_TEST_ROOT:-build/tests}/keyboard-burst")"
PROGRAM=programs/taptest/build/taptest.elf
[ -f "$PROGRAM" ] || { echo "keyboard-burst: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
mkdir -p "$OUT"
# Keep the Unix socket path short even when the checkout path is long.
cleanup() { qemu_kill; rm -rf "$SOCKET_DIR"; }
SOCKET_DIR=$(mktemp -d --tmpdir keyboard-burst.XXXXXX)
trap cleanup EXIT
BASE_FLAGS=${QEMU_FLAGS:-}

for key in dot ret; do
    SESSION="$OUT/$key"
    mkdir -p "$SESSION"
    SOCK="$SOCKET_DIR/qmp"
    rm -f "$SOCK"
    QEMU_FLAGS="$BASE_FLAGS -qmp unix:$SOCK,server=on,wait=off"
    cp bin/os.bin "$SESSION/disk.bin"
    mcopy -i "$SESSION/disk.bin" "$PROGRAM" ::
    qemu_start "$SESSION/disk.bin" "$SESSION"
    trap cleanup EXIT
    wait_shell "$BOOT_TIMEOUT" || echo "  FAIL $key burst: the shell never became ready"

    # The key that is held while the burst arrives is the last one before it.
    if [ "$key" = dot ]; then prefix=taptes; last=t; before=taptest;
    else prefix='taptest.elf args burs'; last=t; before='taptest.elf args burst'; fi
    start=$(wc -l < "$Q_LOG")
    ends=$(log_count '^# end ([^ ]*/)?taptest[.]elf$')
    for ((i = 0; i < ${#prefix}; i++)); do
        c=${prefix:i:1}
        case "$c" in ' ') c=spc;; '.') c=dot;; esac
        qemu_cmd "sendkey $c"
        sleep 0.1 # space key presses, never a boot/command-completion wait
    done
    # The typed text is echoed: that is how to know the keys before the burst have arrived.
    wait_screen "$prefix" 10 || true
    python3 -B scripts/tests/lib/keyboard-qmp.py "$SOCK" down "$last" > "$SESSION/qmp.log"
    wait_screen "$before" 10 || true

    # One QMP request queues all three events while the guest is running.
    python3 -B scripts/tests/lib/keyboard-qmp.py "$SOCK" burst "$key" "$last" >> "$SESSION/qmp.log"
    if [ "$key" = dot ]; then type_line 'elf args burst'; fi
    wait_log '^# end ([^ ]*/)?taptest[.]elf$' "$RUN_TIMEOUT" $((ends + 1)) || echo "  FAIL $key burst: the command did not run"
    tail -n +$((start + 1)) "$Q_LOG" > "$SESSION/run.log"
    qemu_stop || true
    check_that "$key burst: the program got its three arguments, in order" test \
        "$(grep -a '^# argv ' "$SESSION/run.log" | tr '\n' '|')" = "# argv 0 taptest.elf|# argv 1 args|# argv 2 burst|"
    tap_check "$key burst: the program ran to its plan" "$SESSION/run.log"
    check_that "$key burst: exit status 0" test "$(program_status taptest.elf "$SESSION/run.log")" = 0
done
finish keyboard-burst
