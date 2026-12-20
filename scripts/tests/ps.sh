#!/usr/bin/env bash
#
# process_list (syscall 41) and the ps program. The rules are checked on the host too (process-exit.sh);
# this runs the real kernel with its four console shells.
#
# A copy of bin/os.bin gets programs/pstest as pstest.elf. The shell on console 1 runs it right after
# boot, and it reports TAP results on the debug log (programs/pstest): the four shells lead consoles 1-4
# with parent 0, pstest itself is the shell's child on console 1 with its keys; a size of 44 writes one
# entry and returns the count, 43 is -EINVARG and a buffer it can't write -EFAULT, and then nothing is
# written. It must end with status 0. Then ps (0:/bin/ps.elf, by bare name) must exit with status 0 and
# the shell must be ready again after its "# end". Before syscall 41 every call returns -ENOSYS.
# bin/os.bin must not change.
#
# Needs mtools. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=60

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/pstest/build/pstest.elf
host_begin ps "$PROGRAM"
IMAGE="$OUT/ps.img"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" "$PROGRAM" ::pstest.elf

qemu_start "$IMAGE" "$OUT"
status= ps_status= shell_back=
: > "$OUT/pstest.log"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program pstest.elf "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-}"
    cp "${Q_RUN_LOG:-/dev/null}" "$OUT/pstest.log"
    wait_shell "$RUN_TIMEOUT" || true
    track_program ps.elf
    Q_STATUS=
    type_line "ps"
    if wait_shell "$RUN_TIMEOUT" && end_program 5; then
        ps_status="${Q_STATUS:-}"
        # The shell can be ready before ps ends: count its markers up to ps's "# end" and wait for one more.
        ready=$(END_ERE="$Q_END_ERE" awk '$0 == "# ready shell" { n++ } $0 ~ ENVIRON["END_ERE"] { r = n }
            END { print r + 0 }' "$Q_LOG")
        wait_log '^# ready shell$' "$RUN_TIMEOUT" $((ready + 1)) && shell_back=yes
    fi
fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
tap_check "process_list results, as pstest reports them" "$OUT/pstest.log"
check_that "pstest.elf exited with status 0" test "$status" = 0
check_that "ps exited with status 0" test "$ps_status" = 0
check_that "the shell is ready after ps ends" test "$shell_back" = yes
check_image_unchanged
finish ps
