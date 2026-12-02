#!/usr/bin/env bash
# Bounded, owned, readable syscall-7 nodes; rejected lists never publish a child (syscheck.elf ends once,
# its refusals are TAP results; one that starts a child ends twice, and the child's results count).
set -euo pipefail
cd "$(dirname "$0")/../.."
. scripts/qemu-lib.sh
. scripts/tests/lib/syscheck.sh
host_begin command-arguments programs/blank/build/blank.elf
host_check command-arguments -rdynamic -Wl,--wrap=kzalloc -Wl,--wrap=task_copy_from_user \
    -Wl,--wrap=process_load_with_arguments -Wl,--wrap=process_switch -- \
    scripts/tests/host/command-arguments.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
    kernel/isr80h/process.c kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c \
    kernel/string/string.c kernel/memory/memory.c -- programs/blank/build/blank.elf
. scripts/tests/lib/command-limit.sh
check_command_limit
if [ "${HOST_ONLY:-0}" != 0 ]; then host_end; exit 0; fi
IMAGE="$OUT/os.bin"
cp bin/os.bin "$IMAGE"
mcopy -o -i "$IMAGE" programs/syscheck/build/syscheck.elf ::syscheck.elf
syscheck_boot
# Lists that must be refused end once; the ones that fit start a child, so syscheck.elf ends twice.
for mode in ${COMMAND_CASES:-self two bad badsp7 freeroot freenext freesp one mixed readnode max boundary}; do
    case "$mode" in self|two|bad|badsp7|free*) ends=1;; *) ends=2;; esac
    syscheck_run "cmd$mode" "cmd$mode" "$ends" || true
    check_that "cmd$mode: status 0" test "${Q_STATUS:-}" = 0
done
syscheck_finish
check_image_unchanged
finish command-arguments
