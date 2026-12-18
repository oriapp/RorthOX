#!/usr/bin/env bash
#
# The shell keeps the lines typed at it (the last 16, the newest first when Up is pressed), and the
# user library's readline recalls them with Up and Down and lets them be edited like typed ones.
#
# 1. Host check (scripts/tests/host/readline-history.c): the real programs/stdlib/src/rorthox.c and
#    string.c built with the host C compiler, every symbol prefixed with "user_". Scripted keys,
#    an 80x25 screen model, the rules as a plain model: which lines are stored (empty and repeated
#    ones are not, 16 at most, the oldest goes, 1023 bytes at most), Up and Down (the oldest and the
#    typed line are the ends), editing a shown line, lines cut to the buffer, no terminal call
#    without echo, and the screen after every read (no character left over from a longer line).
# 2. QEMU: a copy of bin/os.bin with programs/taptest added. At the shell's prompt:
#    "taptest.elf args one", Enter (its arguments are listed on the debug log); an empty line; Up,
#    Enter: the same command ran again; Up, Backspace x3, "two", Enter: "args two"; then
#    "taptest.elf args p", Up, Up, Down, Down, "q", Enter: "args pq" (the typed line came back);
#    Up x5, Enter: the oldest line, "args one". Each run must list exactly the arguments the keys
#    make, the first command being the only way "one" can come back (the empty line is not stored).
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

OUT=${RORTHOX_TEST_ROOT:-build/tests}/readline-history
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/host-* "$OUT"/*.o "$OUT"/*.txt "$OUT"/*.bin "$OUT"/*.log "$OUT"/screen.ppm
[ -f bin/os.bin ] && [ -f build/config/rorthox-config.h ] && [ -f programs/taptest/build/taptest.elf ] ||
    { echo "readline-history: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

echo "readline-history: host check of the user library's history"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -ffreestanding -fno-builtin -fno-stack-protector -w \
        -I programs/stdlib/src -I build/config \
        -c programs/stdlib/src/rorthox.c -o "$OUT/user-rorthox.o" > "$OUT/host-build.log" 2>&1 &&
    "$HOST_CC" -std=gnu99 -g -O0 -ffreestanding -fno-builtin -fno-stack-protector -w \
        -I programs/stdlib/src -I build/config \
        -c programs/stdlib/src/string.c -o "$OUT/user-string.o" >> "$OUT/host-build.log" 2>&1 &&
    "$OBJCOPY" --prefix-symbols=user_ "$OUT/user-rorthox.o" "$OUT/user-rorthox-prefixed.o" >> "$OUT/host-build.log" 2>&1 &&
    "$OBJCOPY" --prefix-symbols=user_ "$OUT/user-string.o" "$OUT/user-string-prefixed.o" >> "$OUT/host-build.log" 2>&1 &&
    "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -w -I scripts/tests/host -I programs/stdlib/src -I build/config \
        scripts/tests/host/readline-history.c "$OUT/user-rorthox-prefixed.o" "$OUT/user-string-prefixed.o" \
        -o "$OUT/host-check" >> "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log" | head -n 30
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"  "$OUT/host-status.txt" "exit=0" line
check_that "host check: every history case passed" grep -Eq '^readline-history host check: 0 of [0-9]+ cases failed$' "$OUT/host-check.log"

# press <key>...: QEMU key names, one after the other (the sleep only spaces the presses).
press() {
    local key
    for key in "$@"; do
        qemu_cmd "sendkey $key"
        sleep 0.1
    done
}

# The command word: "taptest.elf args " as keys.
COMMAND=(t a p t e s t dot e l f spc a r g s spc)

# arguments <log>: the "# argv" notes of one run, as "word|word|...".
arguments() {
    grep -a '^# argv ' "$1" | sed 's/^# argv [0-9]* //' | tr '\n' '|'
}

# step <name> <keys...>: press the keys (ending in Enter), wait for taptest.elf to end and the shell to ask for the
# next line; its arguments end up in $args[<name>], the failure in $step_failed.
declare -A args
step_failed=0
step() {
    local name="$1"
    shift
    ((step_failed)) && return 0
    track_program taptest.elf
    press "$@"
    if end_program "$RUN_TIMEOUT" && wait_shell "$RUN_TIMEOUT"; then
        args[$name]=$(arguments "$Q_RUN_LOG")
    else
        step_failed=1
        echo "  $name: the program didn't end"
    fi
}

IMG="$OUT/readline-history.bin"
cp bin/os.bin "$IMG"
mcopy -i "$IMG" programs/taptest/build/taptest.elf ::
qemu_start "$IMG" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    # 1. a command; 2. an empty line, then Up, Enter; 3. Up, Backspace x3, two
    step first "${COMMAND[@]}" o n e ret
    track_program taptest.elf
    press ret
    wait_shell "$RUN_TIMEOUT" || step_failed=1
    step again up ret
    step edited up backspace backspace backspace t w o ret
    # 4. a line half typed, a walk up and down the history, more text
    step restored "${COMMAND[@]}" p up up down down q ret
    # 5. further than the oldest
    step oldest up up up up up ret
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

check_that "the typed command ran with its arguments"                          test "${args[first]:-}" = "taptest.elf|args|one|"
check_that "Up, Enter after an empty line ran the same command again"          test "${args[again]:-}" = "taptest.elf|args|one|"
check_that "Up, Backspace x3 and new text ran the edited command"              test "${args[edited]:-}" = "taptest.elf|args|two|"
check_that "Up, Up, Down, Down brought the half typed line back, then typed"   test "${args[restored]:-}" = "taptest.elf|args|pq|"
check_that "Up past the oldest line stays on it"                               test "${args[oldest]:-}" = "taptest.elf|args|one|"

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish readline-history
