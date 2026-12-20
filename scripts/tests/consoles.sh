#!/usr/bin/env bash
#
# Virtual consoles (docs/devices.md "Consoles"): Alt+F1 to Alt+F4 show console 1 to 4, each with its
# own screen, its own keyboard owner and a shell started at boot. Output of a program goes to the
# console it was started on, shown or not; keys go only to the console on the screen.
#
# 1. Host check (scripts/tests/host/tty-screen.c, group "consoles"): the real kernel/arch/i686/tty.c
#    on a VGA page mapped at 0xB8000: output to a hidden console stays in its own cells (also when
#    it scrolls) and leaves the VGA page and the CRT cursor alone; showing a console copies its page
#    and cursor exactly; showing it again does nothing; a panic takes the console on the screen.
#    (keyboard-scancode checks the Alt+F1 to Alt+F4 key bytes.)
# 2. QEMU, a copy of bin/os.bin with taptest.elf:
#    boot      "# ready shell" and "# ready shell2" to "shell4" each come once (four shells)
#    Alt+F2    "taptest.elf args c2" typed after it runs on console 2: its results come, then shell2's
#              next ready marker, and console 1's shell got nothing
#    screen    console 2's page shows the command line (the screen is the feature here)
#    hidden    "taptest.elf holdfault 0:/GO.TXT &" on console 2, then Alt+F1: the program waits while
#              console 1 is shown; once a command on console 1 creates GO.TXT it prints a line (its result
#              comes after the switch), then faults;
#              console 1's page is the same before and after and doesn't show console 2's command line,
#              and the printed line is on console 2's page
#    keys      a command typed after right Alt+F3 and after Ctrl+Alt+F4 runs on console 3 and 4 (their
#              shells are ready again), Alt+F4 again changes nothing (the one use of the kernel's
#              "console n shown" log line besides waiting for a switch), and after Alt+F1 a command
#              typed runs on console 1
#
# Needs mtools. Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=60

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/taptest/build/taptest.elf
host_begin consoles "$PROGRAM"
rm -f "$OUT"/*.bin

echo "consoles: host check of the consoles in the tty"
host_check tty-consoles -- scripts/tests/host/tty-screen.c kernel/string/string.c kernel/memory/memory.c -- consoles
check_that "host check: every consoles case passed" grep -qE '^tty-screen consoles host check: 0 of [1-9][0-9]* cases failed$' "$HOST_LOG"

IMAGE="$OUT/consoles.bin"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" "$PROGRAM" ::taptest.elf
mcopy -i "$IMAGE" "$PROGRAM" ::go.elf

# shown <n>: the kernel's log line for console n put on the screen, at info level (it reaches the debug log)
shown() { klog_lines "$Q_LOG" | grep -cE "^I \[[0-9]+\] tty: console $1 shown\$" || true; }
# first_line <ere>: the number of the first line of the debug log that matches, or 0
first_line() { RE="$1" awk '$0 ~ ENVIRON["RE"] { print NR; found = 1; exit } END { if (!found) print 0 }' "$Q_LOG"; }

echo "consoles: boot"
qemu_start "$IMAGE" "$OUT"
booted=0
if wait_shell "$BOOT_TIMEOUT" && wait_log '^# ready shell2$' "$BOOT_TIMEOUT" && wait_log '^# ready shell3$' "$BOOT_TIMEOUT" &&
   wait_log '^# ready shell4$' "$BOOT_TIMEOUT"; then
    booted=1
    boot_readies="$(log_count '^# ready shell$') $(log_count '^# ready shell2$') $(log_count '^# ready shell3$') $(log_count '^# ready shell4$')"

    # What a command on console 1 adds to its page with nothing else going on: the control for the hidden console below
    screen_dump "$OUT/control-before.bin" || true
    run_program "go.elf touch 0:/CTRL.TXT" "$RUN_TIMEOUT" || true
    wait_shell "$RUN_TIMEOUT" || true
    screen_dump "$OUT/control-after.bin" || true

    # Console 2: keys go to its shell, and the program runs there
    qemu_cmd "sendkey alt-f2"
    wait_log '^I \[[0-9]+\] tty: console 2 shown$' "$RUN_TIMEOUT" || true
    shell1_before=$(log_count '^# ready shell$')
    start_program "taptest.elf args c2"
    end_program "$RUN_TIMEOUT" || true
    c2_status=$Q_STATUS
    c2_log="$OUT/c2.log"
    cp "$Q_RUN_LOG" "$c2_log"
    wait_ready shell2 1 "$RUN_TIMEOUT" && c2_ready=1 || c2_ready=0
    shell1_after=$(log_count '^# ready shell$')
    screen_dump "$OUT/page2.bin" || true

    # A background program on console 2 that waits for a file, then console 1: it prints a line (on its own console)
    # and faults only once console 1 creates the file
    hold_ends=$(log_count '^# end ([^ ]*/)?taptest[.]elf$')
    start_program "taptest.elf holdfault 0:/GO.TXT &"
    qemu_cmd "sendkey alt-f1"
    wait_log '^I \[[0-9]+\] tty: console 1 shown$' "$RUN_TIMEOUT" || true
    screen_dump "$OUT/page1-before.bin" || true
    # Console 1 creates the file: from here on the program prints and faults, with console 1 on the screen
    run_program "go.elf touch 0:/GO.TXT" "$RUN_TIMEOUT" || true
    wait_log '^# end ([^ ]*/)?taptest[.]elf$' "$RUN_TIMEOUT" $((hold_ends + 1)) || true
    wait_shell "$RUN_TIMEOUT" || true
    shown1_line=$(first_line '^I \[[0-9]+\] tty: console 1 shown$')
    released_line=$(first_line '^ok 1 released$')
    fault_line=$(first_line '^# fault 14 .*taptest\.elf$')

    # Right Alt and Ctrl+Alt switch too: a command typed after the key runs on that console, and its shell is ready
    # again there. Alt+F4 on console 4 changes nothing.
    qemu_cmd "sendkey alt_r-f3"
    start_program "taptest.elf pass"
    end_program "$RUN_TIMEOUT" || true
    wait_ready shell3 1 "$RUN_TIMEOUT" && c3_ready=1 || c3_ready=0
    qemu_cmd "sendkey ctrl-alt-f4"
    start_program "taptest.elf pass"
    end_program "$RUN_TIMEOUT" || true
    wait_ready shell4 1 "$RUN_TIMEOUT" && c4_ready=1 || c4_ready=0
    qemu_cmd "sendkey alt-f4"
    qemu_cmd "sendkey alt-f1"
    wait_log '^I \[[0-9]+\] tty: console 1 shown$' "$RUN_TIMEOUT" 2 || true
    shown4=$(shown 4)
    # The fault was over long before this key was handled (a fault runs with interrupts off), so by now everything
    # the program and the fault printed has gone to its place
    screen_dump "$OUT/page1-after.bin" || true
    qemu_cmd "sendkey alt-f2"
    wait_log '^I \[[0-9]+\] tty: console 2 shown$' "$RUN_TIMEOUT" 2 || true
    screen_dump "$OUT/page2-after.bin" || true
    qemu_cmd "sendkey alt-f1"
    wait_log '^I \[[0-9]+\] tty: console 1 shown$' "$RUN_TIMEOUT" 3 || true
    run_program "taptest.elf pass" "$RUN_TIMEOUT" || true
    c1_status=$Q_STATUS
    wait_shell "$RUN_TIMEOUT" && c1_ready=1 || c1_ready=0
fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "boot: four shells, each ready once (shell, shell2, shell3, shell4)" test "$booted ${boot_readies:-}" = "1 1 1 1 1"
tap_check "console 2: the program typed there ran, results and plan" "$c2_log"
check_that "console 2: it got the words typed there, status 0" \
    test "$(grep -a '^# argv 2 ' "$c2_log" 2> /dev/null || true)|${c2_status:-none}" = "# argv 2 c2|0"
check_that "console 2: its shell was ready again, console 1's shell got nothing" \
    test "${c2_ready:-0} ${shell1_after:-x}" = "1 ${shell1_before:-y}"
check_that "console 2's page shows the command typed there" \
    grep -q "taptest.elf args c2" <(vga_to_text "$OUT/page2.bin" 2> /dev/null)
check_that "Alt+F1: console 1's page doesn't show console 2's command" \
    test -s "$OUT/page1-before.bin" -a "$(vga_to_text "$OUT/page1-before.bin" 2> /dev/null | grep -c 'args c2' || true)" = 0
check_that "hidden console: its program ran on after console 1 was shown, then faulted" test \
    "${shown1_line:-0}" -gt 0 -a "${shown1_line:-0}" -lt "${released_line:-0}" -a "${released_line:-0}" -lt "${fault_line:-0}"
check_that "hidden console: the line its program printed while console 1 was shown went to its own console" \
    grep -q "holdfault: still here" <(vga_to_text "$OUT/page2-after.bin" 2> /dev/null)
# added <before> <after>: the text rows of <after> from the last text row of <before> on (what was typed and printed
# after that page), trailing blank rows cut, the file names typed in the two runs made the same
added() {
    local last
    last=$(vga_to_text "$1" 2> /dev/null | awk 'NF { n = NR } END { print n + 0 }')
    vga_to_text "$2" 2> /dev/null | sed -n "$last,\$p" | sed 's/CTRL[.]TXT/GO.TXT/' |
        awk '{ a[NR] = $0 } END { e = NR; while (e > 0 && a[e] == "") e--; for (i = 1; i <= e; i++) print a[i] }'
}
# What console 1 got after its first page is what the same command gives with nothing else going on (the control run
# at the start): none of what the hidden program printed, nor its fault
check_that "hidden console: console 1's page got its own command's rows and nothing the program or the fault printed" \
    test -n "$(added "$OUT/page1-before.bin" "$OUT/page1-after.bin")" -a \
    "$(added "$OUT/page1-before.bin" "$OUT/page1-after.bin")" = "$(added "$OUT/control-before.bin" "$OUT/control-after.bin")"
check_that "right Alt+F3 and Ctrl+Alt+F4 reached the shells of consoles 3 and 4; Alt+F4 again changed nothing" \
    test "${c3_ready:-0} ${c4_ready:-0} ${shown4:-x}" = "1 1 1"
check_that "after Alt+F1 a command typed runs on console 1, status 0" test "${c1_status:-none} ${c1_ready:-0}" = "0 1"
check_image_unchanged
finish consoles
