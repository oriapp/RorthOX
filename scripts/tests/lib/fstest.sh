# Source after scripts/qemu-lib.sh. The QEMU part of the file-* tests that run fstest.elf (programs/fstest).
#
#   fstest_run <image> <outdir> <argument>...
#       boot <image> (it holds fstest.elf), run "fstest.elf <argument>..." at the shell and make the checks every
#       such run has: no kernel panic, the program ended, its TAP lines (tap.h) have no "not ok" and a plan
#       (a "not ok" names the call that went wrong), and its exit status is 0. Then blank.elf runs, which shows the
#       shell has the keyboard back and still starts programs. The debug log of the fstest run is
#       <outdir>/fstest.log, the image is left as the guest wrote it.
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120

fstest_run() {
    local image="$1" Q="$2" status=none after=none
    shift 2
    mkdir -p "$Q"
    : > "$Q/fstest.log"
    qemu_start "$image" "$Q"
    if wait_shell "${BOOT_TIMEOUT:-60}"; then
        run_program "fstest.elf $*" "${RUN_TIMEOUT:-120}" || true
        cp "$Q_RUN_LOG" "$Q/fstest.log"
        status="$Q_STATUS"
        if wait_shell "${RUN_TIMEOUT:-120}" && run_program "blank.elf after" "${RUN_TIMEOUT:-120}"; then after="$Q_STATUS"; fi
    fi
    qemu_stop || true
    check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
    tap_check "fstest.elf $*: every call gave what the contract says" "$Q/fstest.log"
    check_that "fstest.elf $* exited with status 0" test "$status" = 0
    check_that "blank.elf runs afterwards (the shell has the keyboard back)" test "$after" = 0
}
