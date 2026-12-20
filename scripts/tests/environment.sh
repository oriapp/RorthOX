#!/usr/bin/env bash
#
# The environment of a process (syscall 37 get_environment, docs/processes.md "Environment") and
# the user library's getenv, setenv and unsetenv. The pure checks of a block are tested on the host
# by environment-block.sh; this runs the real kernel.
#
# bin/os.bin is copied and given envtest.elf (programs/envtest) and EXPECT.TXT, which holds
# "PATH=" and the DEFAULT_PATH that make wrote to rorthox-config.h from config.mk, a NUL and
# "CONSOLE=1": the environment the kernel gives the shell on console 1. The shell runs
# "envtest.elf": its block (a copy of the shell's) must be exactly
# those bytes and a NUL, every refusal of a bad size or buffer writes nothing, and the library's
# copy changes without the kernel's. Then it starts "envtest.elf child" with syscall 7, whose block
# must be the same. Both report TAP lines on the debug log (programs/stdlib/src/tap.h), the child's
# after the parent's plan. Before syscall 37 every call returns -ENOSYS and the first line is "not ok".
#
# Needs mtools. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/envtest/build/envtest.elf
host_begin environment "$PROGRAM"
IMAGE="$OUT/env.img"
cp bin/os.bin "$IMAGE"
default_path=$(sed -n 's/^#define RORTHOX_DEFAULT_PATH "\(.*\)"$/\1/p' build/config/rorthox-config.h)
check_that "rorthox-config.h has a DEFAULT_PATH" test -n "$default_path"
printf 'PATH=%s\0CONSOLE=1' "$default_path" > "$OUT/expect.txt"
mcopy -i "$IMAGE" "$PROGRAM" ::envtest.elf
mcopy -i "$IMAGE" "$OUT/expect.txt" ::EXPECT.TXT

echo "environment: run envtest.elf"
qemu_start "$IMAGE" "$OUT"
: > "$OUT/envtest.log"
ended=no
if wait_shell "$BOOT_TIMEOUT"; then
    start_program "envtest.elf"
    # The parent and the child it starts: two "# end envtest.elf" lines.
    if end_program "$RUN_TIMEOUT" 2; then ended=yes; fi
    cp "$Q_RUN_LOG" "$OUT/envtest.log"
fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "envtest.elf and its child both ended" test "$ended" = yes
tap_check "get_environment, getenv, setenv and unsetenv gave what the contract says" "$OUT/envtest.log"
check_that "the child reported its block" grep -qE '^ok [0-9]+ child: the block' "$OUT/envtest.log"
check_that "both exited with status 0" test "$(kernel_lines "exit 0" "$OUT/envtest.log" | grep -cE '(^|/)envtest\.elf$')" = 2
check_image_unchanged
finish environment
