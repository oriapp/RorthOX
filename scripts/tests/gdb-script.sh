#!/usr/bin/env bash
#
# The gdb commands of scripts/gdb/rorthox.gdb, run by a batch gdb against the debug image while the
# shell waits for keys:
#   - rx-tasks lists one task per console (the shells), and the current one runs 0:/shell.elf;
#   - rx-log 5 prints the kernel log ring's newest 5 lines: the debug build sends every level to
#     debugcon too, so they are the last 5 kernel log lines there;
#   - rx-pagewalk finds the same physical page for the program's first page as QEMU's own walk
#     (monitor gva2gpa) under the same CR3;
#   - rx-kbd shows Num Lock on (the boot state), no LED update in flight, and the shell getting the keys;
#   - rx-irqs shows a timer (IRQ 0) count above 0 (the shell runs on timer ticks);
#   - rx-locks shows the filesystem lock free and nobody waiting for it or for the disk;
#   - rx-ata reports the disk counters: IRQ 14 has been taken (the request the polled boot reads leave
#     latched is delivered once the first program runs) and no command has timed out or failed;
#   - rx-procs lists the shell, which gets the keys, in its current directory 0:/; it is the first
#     program, so its pid is 1 and its parent 0;
#   - rx-consoles shows console 1 on the screen with its keys going to that shell (pid 1), and a
#     leader (the shell from boot) on every console.
# gdb reaches the gdbstub's Unix socket through scripts/tests/lib/unix_pipe.py (gdb itself connects only
# to TCP ports), so tests running side by side don't share port 1234.
#
# Needs gdb-multiarch and python3. Without gdb-multiarch the test is skipped (exit 77); with
# RORTHOX_REQUIRE_GDB=1 (CI) that is a failure instead.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/gdb-script
rm -rf "$OUT"
mkdir -p "$OUT"
if ! command -v gdb-multiarch > /dev/null; then
    if [ "${RORTHOX_REQUIRE_GDB:-0}" = 1 ]; then
        echo "FAIL gdb-script: gdb-multiarch not found (RORTHOX_REQUIRE_GDB=1)" >&2
        exit 1
    fi
    echo "SKIP gdb-script: gdb-multiarch not found (package gdb-multiarch)"
    exit 77
fi
command -v python3 > /dev/null || { echo "gdb-script: python3 not found" >&2; exit 1; }
for f in out/debug/bin/os.bin out/debug/bin/kernel.debug; do
    [ -f "$f" ] || { echo "gdb-script: $f not found, run 'make PROFILE=debug all' first" >&2; exit 1; }
done
cp out/debug/bin/os.bin "$OUT/os.bin"

GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)

fail() {
    echo "FAIL gdb-script: $*" >&2
    exit 1
}

echo "gdb-script: rx-tasks, rx-log, rx-pagewalk, rx-kbd, rx-irqs, rx-ata, rx-locks, rx-procs and rx-consoles with the shells waiting"
QEMU_FLAGS="-gdb unix:$GDB_DIR/gdb,server=on,wait=off" qemu_start "$OUT/os.bin" "$OUT"
wait_shell 60 || fail "shell did not start"
if RORTHOX_SYMBOLS=out/debug/bin/kernel.debug \
    RORTHOX_GDB_TARGET="| python3 -B scripts/tests/lib/unix_pipe.py $GDB_DIR/gdb" \
    timeout 120 gdb-multiarch -nx -batch -x scripts/gdb/rorthox.gdb \
    -ex 'echo @tasks\n' -ex 'rx-tasks' -ex 'echo @log\n' -ex 'rx-log 5' \
    -ex 'echo @walk\n' -ex 'rx-pagewalk 0x400000' -ex 'echo @qemu\n' -ex 'monitor gva2gpa 0x400000' \
    -ex 'echo @kbd\n' -ex 'rx-kbd' -ex 'echo @irqs\n' -ex 'rx-irqs' -ex 'echo @ata\n' -ex 'rx-ata' \
    -ex 'echo @locks\n' -ex 'rx-locks' -ex 'echo @procs\n' -ex 'rx-procs' -ex 'echo @consoles\n' -ex 'rx-consoles' \
    -ex 'echo @end\n' -ex 'detach' < /dev/null > "$OUT/gdb.log" 2>&1; then status=0; else status=$?; fi
sed 's/^/  /' "$OUT/gdb.log"
echo "exit=$status" > "$OUT/gdb-status.txt"
section() { awk -v start="@$1" '$0 == start { on = 1; next } /^@/ { on = 0 } on' "$OUT/gdb.log"; }
section tasks > "$OUT/tasks.txt"
section log > "$OUT/rx-log.txt"
section walk > "$OUT/walk.txt"
section qemu > "$OUT/qemu-walk.txt"
section kbd > "$OUT/kbd.txt"
section irqs > "$OUT/irqs.txt"
section ata > "$OUT/ata.txt"
section locks > "$OUT/locks.txt"
section procs > "$OUT/procs.txt"
section consoles > "$OUT/consoles.txt"
klog_lines "$Q_LOG" | tail -n 5 > "$OUT/klog-tail.txt"
qemu_stop || :

check "gdb ran the script and the commands"        "$OUT/gdb-status.txt" "exit=0" line
check "no Python errors from the commands"         "$OUT/gdb.log" "Python Exception" absent
consoles=$(kernel_config RORTHOX_CONSOLES) || fail "no RORTHOX_CONSOLES"
check_that "rx-tasks lists one task per console" \
    test "$(grep -cE '^[* ] task ' "$OUT/tasks.txt")" = "$consoles"
check_that "the current task runs 0:/shell.elf" \
    grep -qE '^\* task .* 0:/shell\.elf$' "$OUT/tasks.txt"
check_that "rx-log 5 prints the last 5 kernel log lines" \
    bash -c '[ "$(wc -l < "$1")" = 5 ] && cmp -s "$1" "$2"' _ "$OUT/klog-tail.txt" "$OUT/rx-log.txt"
walk=$(sed -n 's/^0x00400000 -> \(0x[0-9a-f]*\).*/\1/p' "$OUT/walk.txt")
gpa=$(sed -n 's/^gpa: \(0x[0-9a-f]*\).*/\1/p' "$OUT/qemu-walk.txt" | tr -d '\r')
check_that "rx-pagewalk and QEMU find the same page" \
    test -n "$walk" -a -n "$gpa" -a "$((walk))" = "$((${gpa:-0}))"
check_that "rx-kbd: Num Lock on, no LED update in flight, the shell gets the keys" \
    bash -c 'grep -qE "caps off .*num on .*scroll off" "$1" && grep -qE "wanted 0x02 .*idle" "$1" &&
        grep -qE "pid [0-9]+ .*0:/shell\.elf" "$1"' _ "$OUT/kbd.txt"
check_that "rx-irqs: the timer has ticked" grep -qE '^irq +0: [1-9][0-9]*$' "$OUT/irqs.txt"
check_that "rx-ata: IRQ 14 was taken, no command failed or timed out" \
    bash -c 'grep -qE "^irq 14: [1-9][0-9]*$" "$1" && grep -qE "^timeouts: 0 +errors: 0$" "$1"' _ "$OUT/ata.txt"
check_that "rx-locks: the filesystem lock is free and nobody waits for it or for the disk" \
    bash -c 'grep -qx "fs_lock: free" "$1" && [ "$(grep -c "^  none$" "$1")" = 2 ]' _ "$OUT/locks.txt"
check_that "rx-procs: the shell gets the keys and is in 0:/" grep -qE '^\* slot .* [^ ]*shell.elf +cwd 0:/$' "$OUT/procs.txt"
check_that "rx-procs: the shell, the first program, is pid 1 with parent 0" \
    grep -qE '^\* slot +[0-9]+ +pid 1 +parent 0 .*shell\.elf ' "$OUT/procs.txt"
check_that "rx-consoles: console 1 on the screen, its keys to the shell (pid 1)" \
    grep -qE '^\* console 1 +keys to pid 1 0:/shell\.elf ' "$OUT/consoles.txt"
check_that "rx-consoles: every console has its shell as leader" \
    test "$(grep -cE '^[* ] console [0-9]+ .* leader pid [0-9]+ ' "$OUT/consoles.txt")" = "$consoles"
finish gdb-script
