#!/usr/bin/env bash
#
# Backspace at the start of a line must do nothing in the user library's readline: no echo
# (the echo erased the shell's prompt) and nothing stored (K26: 0x08 went into the line, so the
# shell got a command it could not run).
#
# 1. Host check (scripts/tests/host/readline.c): the real programs/stdlib/src/rorthox.c and
#    string.c built with the host C compiler, every symbol prefixed with "user_". Scripted keys,
#    recorded echo, guard bytes around the line buffer: leading backspaces are neither stored nor
#    echoed nor counted against the buffer size; ordinary erasing still works. Line editing
#    (integer keys: arrows, Home, End, Delete, Backspace in the middle, ignored special keys,
#    bytes 0x80/0xff, echo off, the 1023-character echo limit, starts in columns 0/77/79 and on
#    the bottom row where the screen scrolls) against a string model and an 80x25 screen model.
# 2. QEMU: boot bin/os.bin (a copy) with programs/taptest added to the copy. At the shell's
#    prompt (its "# ready shell" marker) the VGA page is read, then backspace is pressed three
#    times and "taptest.elf args rl2", a backspace and "1" are typed. Before Enter the screen must
#    show the typed command right behind the prompt, whose cells are unchanged (the echo didn't
#    erase them), with nothing above that row changed. Then Enter runs the command, which must run
#    with the arguments "args" and "rl1" (the line the shell read: no backspace stored, the typo
#    erased).
# bin/os.bin must not change.
#
# Env: HOST_CC=cc   OBJCOPY=objcopy   BOOT_TIMEOUT=60 (seconds to wait for the shell)
#      RUN_TIMEOUT=30 (for each step)

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
OBJCOPY="${OBJCOPY:-objcopy}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/readline
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/host-* "$OUT"/*.o "$OUT"/*.txt "$OUT"/*.txt.log "$OUT"/*.bin "$OUT"/screen.ppm "$OUT"/debugcon.log "$OUT"/monitor.log
[ -f bin/os.bin ] || { echo "readline: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

echo "readline: host check of the user library's readline"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -ffreestanding -fno-builtin -fno-stack-protector -w \
        -I programs/stdlib/src -I build/config \
        -c programs/stdlib/src/rorthox.c -o "$OUT/user-rorthox.o" > "$OUT/host-build.log" 2>&1 &&
    "$HOST_CC" -std=gnu99 -g -O0 -ffreestanding -fno-builtin -fno-stack-protector -w \
        -I programs/stdlib/src -I build/config \
        -c programs/stdlib/src/string.c -o "$OUT/user-string.o" >> "$OUT/host-build.log" 2>&1 &&
    "$OBJCOPY" --prefix-symbols=user_ "$OUT/user-rorthox.o" "$OUT/user-rorthox-prefixed.o" >> "$OUT/host-build.log" 2>&1 &&
    "$OBJCOPY" --prefix-symbols=user_ "$OUT/user-string.o" "$OUT/user-string-prefixed.o" >> "$OUT/host-build.log" 2>&1 &&
    "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -w -I scripts/tests/host -I build/config \
        scripts/tests/host/readline.c "$OUT/user-rorthox-prefixed.o" "$OUT/user-string-prefixed.o" \
        -o "$OUT/host-check" >> "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log" | head -n 30
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"  "$OUT/host-status.txt" "exit=0" line
check "host check: every readline case passed"     "$OUT/host-check.log"  "readline host check: 0 of 33 cases failed" line

# keys <key>...: press QEMU keys one after the other.
keys() {
    local key
    for key in "$@"; do
        qemu_cmd "sendkey $key"
        sleep 0.1
    done
}

PROGRAM=programs/taptest/build/taptest.elf
[ -f "$PROGRAM" ] || { echo "readline: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
IMG="$OUT/readline.bin"
cp bin/os.bin "$IMG"
mcopy -i "$IMG" "$PROGRAM" ::

echo "readline: backspaces at the prompt, then taptest.elf args rl1 with one typo"
qemu_start "$IMG" "$OUT"
ran=0 typed=0 args=
command="taptest.elf args rl1"
if wait_shell "$BOOT_TIMEOUT" && screen_dump "$OUT/before.bin"; then
    # The prompt's row is the last one with text before the keys.
    p=$(vga_to_text "$OUT/before.bin" | awk 'NF { r = NR - 1 } END { print r + 0 }')
    track_program taptest.elf
    keys backspace backspace backspace
    keys t a p t e s t dot e l f spc a r g s spc r l 2 backspace 1
    # The screen is read before Enter, when the prompt row shows the whole command.
    deadline=$((SECONDS + RUN_TIMEOUT))
    while ((SECONDS < deadline)) && qemu_running; do
        if screen_dump "$OUT/typed.bin"; then
            text=$(vga_row "$OUT/typed.bin" "$p")
            k=$((${#text} - ${#command}))
            if [ "$k" -ge 1 ] && [ "${text:k}" = "$command" ]; then typed=1; break; fi
        fi
        sleep 0.3
    done
    keys ret
    end_program "$RUN_TIMEOUT" && ran=1
    args=$(grep -a '^# argv ' "$Q_RUN_LOG" | tr '\n' '|')
    # The shell got the keyboard back.
    run_program "blank.elf" "$RUN_TIMEOUT" || true
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
check_that "the command ran" test "$ran" = 1
check_that "the shell still starts a program afterwards" test "${Q_STATUS:-}" = 0

check_that "the shell read the line taptest.elf args rl1 (no backspace stored, the typo erased)" test \
    "$args" = "# argv 0 taptest.elf|# argv 1 args|# argv 2 rl1|"
check_that "before Enter the prompt row ends with the command, behind the prompt" test "$typed" = 1
if [ "$typed" = 1 ]; then
    check_that "the prompt's cells are unchanged" test \
        "$(vga_cells "$OUT/typed.bin" "$p" 0 "$k")" = "$(vga_cells "$OUT/before.bin" "$p" 0 "$k")"
    above=$(vga_changed "$OUT/before.bin" "$OUT/typed.bin" | awk -v p="$p" '$1 < p * 80' | head -n 3)
    check_that "nothing above the prompt row changed" test -z "$above"
fi

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish readline
