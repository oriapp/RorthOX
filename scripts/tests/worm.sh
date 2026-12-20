#!/usr/bin/env bash
#
# The worm game in 0:/bin (programs/worm), started by bare name through the shell's PATH. The game writes
# "# ready worm" to the debug log once its first page is drawn, and "# worm <steps> <how>" when it ends (quit,
# wall, self or filled); its exit status comes from the kernel's "# exit" line. The rules themselves are the
# host check worm-game.sh. One session on a copy of bin/os.bin:
#   worm   q right after the marker: exit status 0, ended by quit.
#   worm   no keys: the worm runs into the right wall and the game ends by itself, exit status 0, ended by
#          wall. While it runs, the border's top left corner cell is '+'.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=30

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

host_begin worm
rm -f "$OUT"/*.img "$OUT"/*.bin
IMAGE="$OUT/worm.img"
cp bin/os.bin "$IMAGE"

# worm_end: how the run that just ended says the game ended ("<how>" of its "# worm <steps> <how>" line).
worm_end() {
    { grep -aE '^# worm [0-9]+ [a-z]+$' "$Q_RUN_LOG" || :; } | tail -n 1 | cut -d' ' -f4
}

quit_status=none quit_end=none wall_status=none wall_end=none corner=none
echo "worm: boot"
qemu_start "$IMAGE" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    track_program worm.elf
    type_line worm
    wait_ready worm 1 "$RUN_TIMEOUT" && qemu_cmd "sendkey q"
    end_program "$RUN_TIMEOUT" && quit_status=${Q_STATUS:-none}
    quit_end=$(worm_end)

    wait_shell "$RUN_TIMEOUT" || true
    track_program worm.elf
    type_line worm
    if wait_ready worm 1 "$RUN_TIMEOUT" && screen_dump "$OUT/page.bin"; then
        corner=$(od -An -tx1 -N1 "$OUT/page.bin" | tr -d ' ')
    fi
    end_program "$RUN_TIMEOUT" && wall_status=${Q_STATUS:-none}
    wall_end=$(worm_end)
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

check_that "q: exit status 0" test "$quit_status" = 0
check_that "q: the game ended by quit" test "$quit_end" = quit
check_that "while it runs, the border's top left corner cell is '+'" test "$corner" = 2b
check_that "no keys: the game ends by itself with exit status 0" test "$wall_status" = 0
check_that "no keys: the worm ran into the wall" test "$wall_end" = wall
host_end
