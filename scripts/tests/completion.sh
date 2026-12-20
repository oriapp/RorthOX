#!/usr/bin/env bash
#
# Tab completion at the shell's prompt (programs/shell/src/complete.c through the user library's readline).
#
# 1. Host check (scripts/tests/host/completion.c): the real complete.c, rorthox.c and string.c built with the
#    host C compiler, every symbol prefixed with "user_", over a fake readdir: the command word from the
#    builtins and the PATH directories (".elf" left off), other words from their directory part (a '/' after a
#    directory), matching in any case, the longest common prefix, the 64-candidate listing, and readline's side
#    (text in at the cursor, a second Tab lists and shows prompt and line again).
# 2. QEMU: a copy of bin/os.bin with taptest.elf in 0:/, SUB/FILE.TXT and CMP/ALPHA1.TXT, CMP/ALPHA2.TXT. At the
#    shell (Tab written as <Tab>):
#      tapt<Tab> args x               taptest gets "taptest args x" (a program in a PATH directory, .elf left off)
#      bint<Tab>args y                bintest.elf (a copy of taptest the test puts in 0:/bin) gets "args y"
#      cat SU<Tab>FI<Tab>             cat SUB/FILE.TXT ends with status 0 (a directory, then a file in it)
#      taptest.elf args CMP/al<Tab>   two candidates: the word is their common prefix, "CMP/alPHA"
#      taptest.elf args CMP/al<Tab><Tab><Tab>1<Tab>
#                                     the third Tab lists them, the line goes on where it was: "CMP/alPHA1.TXT"
#    The arguments are taptest's "# argv" notes, the statuses the kernel's "# exit" lines.
# bin/os.bin must not change.
#
# Env: HOST_CC=cc   OBJCOPY=objcopy   BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=30 (per step)

set -euo pipefail
cd "$(dirname "$0")/../.."
OBJCOPY="${OBJCOPY:-objcopy}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

host_begin completion programs/taptest/build/taptest.elf
rm -f "$OUT"/*.o "$OUT"/*.bin "$OUT"/files/*

echo "completion: host check of the shell's completer and readline's Tab"
# user_<file>.o: one user source, built for the host and with "user_" in front of every symbol.
user_object() {
    local name
    name=$(basename "$1" .c)
    "$HOST_CC" -std=gnu99 -g -O0 -ffreestanding -fno-builtin -fno-stack-protector -w \
        -I programs/stdlib/src -I programs/shell/src -I build/config -c "$1" -o "$OUT/$name.o" &&
        "$OBJCOPY" --prefix-symbols=user_ "$OUT/$name.o" "$OUT/user_$name.o"
}
if ! { user_object programs/shell/src/complete.c && user_object programs/stdlib/src/rorthox.c &&
        user_object programs/stdlib/src/string.c; } > "$OUT/host-objects.log" 2>&1; then
    head -n 10 "$OUT/host-objects.log" | sed 's/^/  /'
fi
host_check completion -I programs/stdlib/src -I programs/shell/src -- scripts/tests/host/completion.c \
    "$OUT/user_complete.o" "$OUT/user_rorthox.o" "$OUT/user_string.o" --
host_cases "host check" checks command path prefix list readline

# The arguments of the last taptest run: its "# argv" notes as "word|word|...".
arguments() {
    { grep -a '^# argv ' "$Q_RUN_LOG" || :; } | sed 's/^# argv [0-9]* //' | tr '\n' '|'
}

# step <tag> <program> <keys>: type the keys and Enter, wait for <program> to end and the shell's next prompt.
# Its status goes to $status[<tag>], taptest's arguments to $args[<tag>].
declare -A status args
step() {
    local tag="$1" program="$2"
    qemu_running || return 0
    track_program "$program"
    type_line "$3"
    if end_program "$RUN_TIMEOUT" && wait_shell "$RUN_TIMEOUT"; then
        status[$tag]=${Q_STATUS:-none}
        args[$tag]=$(arguments)
    else
        echo "  $tag: $program didn't end"
    fi
}

mkdir -p "$OUT/files"
echo "a file" > "$OUT/files/FILE.TXT"
IMAGE="$OUT/completion.bin"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" programs/taptest/build/taptest.elf ::
mmd -i "$IMAGE" ::SUB ::CMP
mcopy -i "$IMAGE" programs/taptest/build/taptest.elf ::bin/bintest.elf
mcopy -i "$IMAGE" "$OUT/files/FILE.TXT" ::SUB/
mcopy -i "$IMAGE" "$OUT/files/FILE.TXT" ::CMP/ALPHA1.TXT
mcopy -i "$IMAGE" "$OUT/files/FILE.TXT" ::CMP/ALPHA2.TXT

qemu_start "$IMAGE" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    step command taptest.elf $'tapt\t args x'
    step bin bintest.elf $'bint\targs y'
    step file cat.elf $'cat SU\tFI\t'
    step prefix taptest.elf $'taptest.elf args CMP/al\t'
    step list taptest.elf $'taptest.elf args CMP/al\t\t\t1\t'
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

check_that "a program in a PATH directory completes without .elf" test "${args[command]:-}" = "taptest|args|x|"
bin_args=${args[bin]:-}
check_that "a program in 0:/bin completes and runs" test "${status[bin]:-}" = 0 -a "${bin_args#*|}" = "args|y|"
check_that "a directory, then a file in it, complete: cat exits with 0" test "${status[file]:-}" = 0
check_that "two candidates: the word becomes their common prefix" test "${args[prefix]:-}" = "taptest.elf|args|CMP/alPHA|"
check_that "the listing Tab keeps the line: the word goes on and completes" \
    test "${args[list]:-}" = "taptest.elf|args|CMP/alPHA1.TXT|"
check_image_unchanged
finish completion
