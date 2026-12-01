#!/usr/bin/env bash
#
# The shell's command list belongs to the user library: every command, run or refused, gives its
# nodes back, an allocation failure never runs a prefix of the command, and a command with more
# than MAX_COMMAND_ARGUMENTS words (config.mk, the program name included) is refused without
# starting a program.
#
# 1. Host check (scripts/tests/host/shell-command.c): the real programs/stdlib/src/rorthox.c and
#    string.c built with the host C compiler, every symbol prefixed with "user_", with stand-ins
#    for the malloc, free and system syscalls. rorthox_parse_command() with 0, 1, MAX-1, MAX,
#    MAX+1 and more words, repeated, leading and trailing spaces and a tab inside a word (also at
#    MAX and MAX+1 words: a tab doesn't split a word, so they are a list and a refusal), with
#    each node's allocation failing in turn, and many calls in a row; rorthox_system_run() the
#    same way: the syscall gets the whole list once, the list is freed after it returns and its
#    result is returned.
# 2. QEMU: boot a copy of bin/os.bin with programs/taptest added, count the free kernel heap
#    blocks while the shell is idle, press Enter on an empty line, type a command of MAX+1 words
#    ("taptest.elf args x ..."): the shell asks for the next line, no program started (taptest.elf
#    leaves a result and an exit line when it runs), no heap block kept. Then a command of MAX words
#    with repeated spaces runs taptest.elf, which lists its arguments on the debug log: all MAX of
#    them, the last one as the last, and again no heap block is kept. blank.elf must start
#    afterwards from the same shell. The heap table is read through the QEMU monitor while the
#    shell waits for keys.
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

OUT=${RORTHOX_TEST_ROOT:-build/tests}/shell-command
mkdir -p "$OUT"
# Remove the last run's results, so the checks below only see this run.
rm -f "$OUT"/host-* "$OUT"/*.o "$OUT"/*.txt "$OUT"/*.log "$OUT"/*.bin "$OUT"/screen.ppm
[ -f bin/os.bin ] && [ -f build/config/rorthox-config.h ] || { echo "shell-command: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
MAX=$(awk '$1 == "#define" && $2 == "RORTHOX_MAX_COMMAND_ARGUMENTS" { print $3 }' build/config/rorthox-config.h)
MAX=$((MAX))

echo "shell-command: host check of the user library's command parser"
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
        scripts/tests/host/shell-command.c "$OUT/user-rorthox-prefixed.o" "$OUT/user-string-prefixed.o" \
        -o "$OUT/host-check" >> "$OUT/host-build.log" 2>&1; then
    if "$OUT/host-check" > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    head -n 30 "$OUT/host-check.log" | sed 's/^/  /'
    [ "$(wc -l < "$OUT/host-check.log")" -le 30 ] || { echo "  ..."; tail -n 1 "$OUT/host-check.log" | sed 's/^/  /'; }
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"  "$OUT/host-status.txt" "exit=0" line
check "host check: every parser case passed"       "$OUT/host-check.log"  "shell-command host check: 0 of"

# One word more than the limit: taptest.elf, "args", x repeated, "over".
over="taptest.elf args"
for ((i = 2; i < MAX; i++)); do over+=" x"; done
over+=" over"
# Exactly the limit, with repeated spaces before, between and after the words.
fits=" taptest.elf  args"
for ((i = 3; i < MAX; i++)); do fits+="  y"; done
fits+="  fits "

echo "shell-command: an empty line, $((MAX + 1)) words, then $MAX words"
IMG="$OUT/shell-command.bin"
cp bin/os.bin "$IMG"
mcopy -i "$IMG" programs/taptest/build/taptest.elf ::
: > "$OUT/counts.txt"
qemu_start "$IMG" "$OUT"
counts=()
fits_status= blank_status=
if wait_shell "$BOOT_TIMEOUT" && n=$(heap_free_blocks); then
    counts+=("$n")
    # An empty line: the shell asks for the next one and keeps nothing.
    track_program taptest.elf
    qemu_cmd "sendkey ret"
    if wait_shell "$RUN_TIMEOUT" && n=$(heap_free_blocks); then
        counts+=("$n")
        # Too many words: the shell prints its message and asks for the next line.
        start_program "$over"
        if wait_shell "$RUN_TIMEOUT" && n=$(heap_free_blocks); then
            counts+=("$n")
            # Exactly the limit: taptest.elf lists its arguments and ends.
            track_program taptest.elf
            type_line "$fits"
            if end_program "$RUN_TIMEOUT"; then
                fits_status=$Q_STATUS
                cp "$Q_RUN_LOG" "$OUT/fits.log"
                wait_shell "$RUN_TIMEOUT" && n=$(heap_free_blocks) && counts+=("$n")
                run_program "blank.elf after" "$RUN_TIMEOUT" && blank_status=$Q_STATUS
            fi
        fi
    fi
fi
qemu_stop || true
[ -f "$OUT/fits.log" ] || : > "$OUT/fits.log"

echo "  free blocks: ${counts[*]:-none} (no command may keep one)"
for k in 1 2 3; do
    [ "${#counts[@]}" -gt "$k" ] && echo "step $k kept=$((counts[k - 1] - counts[k]))" >> "$OUT/counts.txt"
done
# taptest.elf started once: the command of $MAX + 1 words started nothing. The kernel writes "# end"
# when a program ends, also when it faulted, so a started copy is counted whatever happened to it.
runs=$(log_count '^# end ([^ ]*/)?taptest[.]elf$')

check "no kernel panic (debug log)"                    "$Q_LOG" "$Q_PANIC" absent
check_that "the empty line kept no heap block"         grep -qx "step 1 kept=0" "$OUT/counts.txt"
check_that "the refused command kept no heap block"    grep -qx "step 2 kept=0" "$OUT/counts.txt"
check_that "the refused command ran nothing (taptest.elf ran once, for the $MAX words)" test "$runs" = 1
check_that "$MAX words: the program ended with status 0" test "$fits_status" = 0
check_that "$MAX words: the program got the last one, as argument $((MAX - 1))" grep -qx "# argv $((MAX - 1)) fits" "$OUT/fits.log"
check_that "$MAX words: the program got exactly $MAX arguments" test "$(grep -c '^# argv ' "$OUT/fits.log")" = "$MAX"
tap_check "$MAX words: the program's results" "$OUT/fits.log"
check_that "the $MAX-word command kept no heap block"  grep -qx "step 3 kept=0" "$OUT/counts.txt"
check_that "the shell still starts programs afterwards (blank.elf, status 0)" test "$blank_status" = 0

hash_after=$(sha256sum bin/os.bin | cut -d' ' -f1)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish shell-command
