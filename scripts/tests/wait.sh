#!/usr/bin/env bash
#
# wait and exit statuses (docs/processes.md "Waiting for a child"). The records ring, the keyboard
# hand-back rule and children of 6/7 are tested on the host by process-exit.sh; this runs the real kernel.
#
# bin/os.bin is copied and given programs/spawntst as spawntst.elf and again as spchild.elf (its
# child modes). "spawntst.elf wait" spawns children that end with 0, 3, -1, by a page fault and by
# breaking a pledge and reports the statuses wait gives (-EFAULT for the fault, -EPERM for the
# pledge), NOHANG before and after a child ends,
# every -ECHILD, -EINVARG and -EFAULT case, a NULL status, a refused status that leaves the record for a later
# wait, and that wait blocks while a child sleeps 300 ms. Last a foreground child ends: the key sent
# after spawntst's ready marker must reach spawntst (the keyboard came back), not the shell. The
# kernel heap has as many free blocks at the prompt after the run as before. Before wait every call
# returns -ENOSYS.
#
# Needs mtools. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=180

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/spawntst/build/spawntst.elf
host_begin wait "$PROGRAM"
IMAGE="$OUT/wait.img"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" "$PROGRAM" ::spawntst.elf
mcopy -i "$IMAGE" "$PROGRAM" ::spchild.elf

echo "wait: statuses, errors, blocking and the keyboard"
qemu_start "$IMAGE" "$OUT"
counts=()
: > "$OUT/wait.log"
if wait_shell "$BOOT_TIMEOUT" && n=$(heap_free_blocks); then
    counts+=("$n")
    start_program "spawntst.elf wait"
    # The key goes after the foreground child ended and spawntst is ready for it.
    if wait_log '^# ready spawntst$' "$RUN_TIMEOUT" 1; then
        qemu_cmd "sendkey k"
    fi
    if end_program "$RUN_TIMEOUT" && wait_shell "$RUN_TIMEOUT" && n=$(heap_free_blocks); then
        counts+=("$n")
    fi
    run_log
    cp "$Q_RUN_LOG" "$OUT/wait.log"
fi
qemu_stop || true

echo "  free blocks: ${counts[*]:-none} (the run may keep none)"
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
tap_check "wait: the caller's results" "$OUT/wait.log"
check_that "wait: spawntst.elf exited with status 0" test "$(program_status spawntst.elf "$OUT/wait.log")" = 0
check_that "the children's exits as the kernel logged them: 0, 3, -1" \
    test "$(kernel_lines exit "$OUT/wait.log" | grep -E '(^|/)spchild\.elf$' | awk '{ print $3 }' | head -n 3 | tr '\n' ' ')" = "0 3 -1 "
check_that "the run kept no heap block" test "${#counts[@]}" -ge 2 -a "${counts[0]}" = "${counts[1]:-}"
check_image_unchanged
finish wait
