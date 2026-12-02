# Shared ring-3 probe session for the syscall tests: syscheck.elf modes run one after the other in one
# boot, each through the shell, and are judged by the program's TAP lines, its "# end" lines in the debug
# log, and the shell still starting programs afterwards (README "Testing"). The caller sets OUT and
# IMAGE (a copy of bin/os.bin with syscheck.elf in it) and ends with syscheck_finish and finish.
# Each invocation of a QEMU-bearing test must run under timeout 120.

SYSCHECK_ENDS=0
SYSCHECK_DEAD=0
# The kernel's end line for a program: the last part of its path is its name.
syscheck_end_ere() { echo "^# end ([^ ]*/)?${1//./[.]}\$"; }

# syscheck_boot: boot IMAGE and wait for the shell's ready marker.
syscheck_boot() {
    qemu_start "$IMAGE" "$OUT/session"
    if ! wait_shell "${BOOT_TIMEOUT:-60}"; then
        echo "  FAIL the shell did not start"
        failures=$((failures + 1))
        SYSCHECK_DEAD=1
    fi
}

# syscheck_run <name> <arguments> [ends] [other]: type "syscheck.elf <arguments>" and, if SYSCHECK_DURING names a
# function, call it (for a mode that waits for keys: it reads what it needs at its "# ready syscheck" markers and
# sends the keys). Then wait for <ends> (default 1)
# "# end" lines of syscheck.elf (a mode that starts a child ends twice), and for one of <other> (the name of a
# program such as a raw file that syscheck starts) when given. Then the results of the run must agree (tap_check).
# Q_RUN_LOG holds the run's log lines and Q_STATUS the status of the last syscheck.elf.
syscheck_run() {
    local name="$1" args="$2" ends="${3:-1}" other="${4:-}"
    [ "$SYSCHECK_DEAD" = 0 ] || return 1
    SYSCHECK_ENDS=$((SYSCHECK_ENDS + ends))
    start_program "syscheck.elf $args"
    if [ -n "${SYSCHECK_DURING:-}" ] && ! "$SYSCHECK_DURING"; then
        echo "  FAIL $name: $SYSCHECK_DURING did not get what it waited for"
        failures=$((failures + 1))
    fi
    if ! end_program "${RUN_TIMEOUT:-120}" "$ends"; then
        echo "  FAIL $name: the program did not end"
        failures=$((failures + 1))
        SYSCHECK_DEAD=1
    elif [ -n "$other" ] && ! wait_log "$(syscheck_end_ere "$other")" "${RUN_TIMEOUT:-120}"; then
        echo "  FAIL $name: $other did not end"
        failures=$((failures + 1))
        SYSCHECK_DEAD=1
    fi
    run_log
    tap_check "$name: results and plan agree"
}

# syscheck_finish: the shell still starts a program, no syscheck.elf ended more often than the runs asked for (a
# child that should have been refused would add one), no panic. Stops QEMU.
syscheck_finish() {
    if [ "$SYSCHECK_DEAD" = 0 ]; then
        run_program "blank.elf" "${RUN_TIMEOUT:-120}" || true
        check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0
    fi
    check_that "syscheck.elf ended $SYSCHECK_ENDS times, no more" \
        test "$(log_count "$(syscheck_end_ere syscheck.elf)")" = "$SYSCHECK_ENDS"
    qemu_stop || true
    check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
}
