#!/usr/bin/env bash
#
# Program lookup: syscalls 6 and 7 look a bare program name (no '/' or ':') up in the directories
# of PROGRAM_SEARCH_PATHS in config.mk, in order ("0:/" and then "0:/bin/"), and go on to the next
# one only when the name isn't there. Any other load error stops the lookup.
#
# 1. Host check (scripts/tests/host/program-lookup.c, AddressSanitizer): the real syscall 6 and 7
#    handlers with a recording loader; order, first match wins, only "not found" goes on, names
#    with '/' or ':' are tried once from the root, length bounds per directory, and the results
#    callers see (-EIO when nothing was found). See that file for the cases.
# 2. QEMU: a copy of bin/os.bin gets programs/looktest as 0:/looktest.elf, blank.elf as 0:/pick.elf,
#    and in 0:/brk.elf the first 40 bytes of blank.elf (ELF magic, broken header), an empty
#    0:/empty.elf and 0:/big.elf one byte over the raw program limit. Directory 0:/bin/ gets copies
#    of looktest.elf named binonly.elf, pick.elf, brk.elf, empty.elf and big.elf; started that way,
#    looktest.elf writes "# payload <argc>" and "# argv <i> <word>" notes to the debug log. One
#    session; which file each program ran from is the kernel's "# end <path>" line:
#      neg       looktest.elf asks syscall 7 for brk.elf, empty.elf, big.elf (refused, -2), nosuch.elf (-1)
#                and the directory bin (-EISDIR), and syscall 6 for brk.elf and nosuch.elf (0): looktest.elf's
#                results, and no copy in bin/ runs
#      s6 root   syscall 6 starts pick.elf: blank.elf from the root runs, not the bin/ copy
#      s6 bin    syscall 6 starts binonly.elf from bin/
#      shell bin the shell starts "binonly.elf shtag" (only in bin/, found through its PATH), argv[0] is the name as typed
#      s7 bin    syscall 7 starts binonly.elf from bin/ with its arguments unchanged
#      s7 root   syscall 7 starts pick.elf with arguments: blank.elf from the root runs, not the bin/ copy
#    and blank.elf still starts afterwards (the shell looks names up through its own PATH: shell-jobs).
#    At the end the programs that ended are exactly these (each path as often as listed above), so no
#    other copy ran. bin/os.bin must not change.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=20 (per step)

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-20}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/program-lookup
LOOKTEST=programs/looktest/build/looktest.elf
BLANK=programs/blank/build/blank.elf
IMAGE="$OUT/program-lookup.bin"
mkdir -p "$OUT"
[ -f bin/os.bin ] && [ -f "$LOOKTEST" ] && [ -f "$BLANK" ] && [ -f build/config/rorthox-config.h ] ||
    { echo "program-lookup: run 'make all' first" >&2; exit 1; }
# The search list the kernel was built with, from the build's config header: "0:/","0:/bin/",
paths=$(sed -n 's/^#define RORTHOX_PROGRAM_SEARCH_PATHS //p' build/config/rorthox-config.h | tr ',' ' ' | tr -d '"')
paths=$(echo $paths)
[ "$paths" = "0:/ 0:/bin/" ] ||
    { echo "program-lookup: the search list is \"$paths\", this test's image needs 0:/ and 0:/bin/" >&2; exit 1; }
rm -rf "$OUT/files"
rm -f "$OUT"/*.txt "$OUT"/*.log "$OUT"/*.bin "$OUT"/host-*
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

echo "program-lookup: host check of the lookup (AddressSanitizer)"
host_status="not built"
if "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -rdynamic -w -fsanitize=address -fno-omit-frame-pointer \
        -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I build/config -I scripts/tests/host \
        scripts/tests/host/program-lookup.c scripts/tests/host/kalloc.c kernel/isr80h/process.c \
        kernel/string/string.c kernel/memory/memory.c -o "$OUT/host-check" > "$OUT/host-build.log" 2>&1; then
    if ASAN_OPTIONS=detect_leaks=0 "$OUT/host-check" $paths > "$OUT/host-check.log" 2>&1; then host_status=0; else host_status=$?; fi
    sed 's/^/  /' "$OUT/host-check.log" | head -n 30
else
    echo "  host build failed, see $OUT/host-build.log"
    head -n 10 "$OUT/host-build.log" | sed 's/^/  /' || true
fi
echo "exit=$host_status" > "$OUT/host-status.txt"
check "host check built and exited with status 0"  "$OUT/host-status.txt" "exit=0" line
check "no AddressSanitizer report"                 "$OUT/host-check.log"  "AddressSanitizer" absent
check "host check: every lookup case passed"       "$OUT/host-check.log"  "program-lookup host check: 0 of"

# The test image: only copies, never bin/os.bin itself.
mkdir -p "$OUT/files"
head -c 40 "$BLANK" > "$OUT/files/brk.elf"
: > "$OUT/files/empty.elf"
head -c $((0x100001)) /dev/zero > "$OUT/files/big.elf"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" "$LOOKTEST" ::looktest.elf
mcopy -i "$IMAGE" "$BLANK" ::pick.elf
mcopy -i "$IMAGE" "$OUT/files/brk.elf" "$OUT/files/empty.elf" "$OUT/files/big.elf" ::
mdir -i "$IMAGE" ::bin > /dev/null 2>&1 || mmd -i "$IMAGE" ::bin   # the image already has bin/
for name in binonly pick brk empty big; do
    mcopy -i "$IMAGE" "$LOOKTEST" "::bin/$name.elf"
done
{
    for f in looktest.elf:"$LOOKTEST" pick.elf:"$BLANK" brk.elf:"$OUT/files/brk.elf" empty.elf:"$OUT/files/empty.elf" \
             big.elf:"$OUT/files/big.elf" bin/binonly.elf:"$LOOKTEST" bin/pick.elf:"$LOOKTEST" bin/brk.elf:"$LOOKTEST" \
             bin/empty.elf:"$LOOKTEST" bin/big.elf:"$LOOKTEST"; do
        mcopy -n -i "$IMAGE" "::${f%%:*}" "$OUT/files/readback" && cmp -s "$OUT/files/readback" "${f#*:}" &&
            echo "same ${f%%:*}"
    done
} > "$OUT/fixture.txt" 2>&1 || true
[ "$(grep -c '^same ' "$OUT/fixture.txt")" -eq 10 ] && echo "all 10" >> "$OUT/fixture.txt"
check "fixture: every file reads back from the test image" "$OUT/fixture.txt" "all 10" line

# step <tag> <command> [<ERE of the end line of the program the command starts>]: type the command, wait for
# its program's end and, when there is one, for the end of the program it started (one more of those than
# before). The log lines of the step go to step-<tag>.log and the exit status of the command to statuses.
step() {
    local tag="$1" command="$2" child="${3:-}" n=0
    qemu_running || return 0
    [ -z "$child" ] || n=$(log_count "$child")
    run_program "$command" "$RUN_TIMEOUT" || { echo "  $tag: no end for \"$command\""; return 0; }
    [ -z "$child" ] || wait_log "$child" "$RUN_TIMEOUT" $((n + 1)) || echo "  $tag: the program it starts did not end"
    run_log
    cp "$Q_RUN_LOG" "$OUT/step-$tag.log"
    echo "$tag $Q_STATUS" >> "$OUT/statuses.txt"
}

: > "$OUT/statuses.txt"
qemu_start "$IMAGE" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    step neg        "looktest.elf neg"
    step s6-root    "looktest.elf s6 pick.elf"        '^# end 0:/pick[.]elf$'
    step s6-bin     "looktest.elf s6 binonly.elf"     '^# end 0:/bin/binonly[.]elf$'
    step shell-bin  "binonly.elf shtag"
    step s7-bin     "looktest.elf s7 binonly.elf s7b" '^# end 0:/bin/binonly[.]elf$'
    step s7-root    "looktest.elf s7 pick.elf s7p"    '^# end 0:/pick[.]elf$'
    step recovery   "blank.elf recovery"
fi
qemu_stop || true
for tag in neg s6-root s6-bin shell-bin s7-bin s7-root recovery; do
    [ -f "$OUT/step-$tag.log" ] || : > "$OUT/step-$tag.log"
done

# Every program that ended, by the path the kernel ran it from, and how often.
sed -n 's/^# end //p' "$Q_LOG" | LC_ALL=C sort | uniq -c | sed 's/^ *//' > "$OUT/ends.txt"
printf '%s\n' "3 0:/bin/binonly.elf" "1 0:/blank.elf" "5 0:/looktest.elf" "2 0:/pick.elf" > "$OUT/ends-expected.txt"
# The notes of the programs started from bin/.
note() { grep -qx "$2" "$OUT/step-$1.log"; }

check "no kernel panic (debug log)"                   "$Q_LOG" "$Q_PANIC" absent
check_that "every step's first program exited with status 0" cmp -s "$OUT/statuses.txt" <(printf '%s\n' "neg 0" "s6-root 0" "s6-bin 0" "shell-bin 0" "s7-bin 0" "s7-root 0" "recovery 0")
tap_check "neg: syscalls 7 and 6 on broken, empty, too big and missing names" "$OUT/step-neg.log"
check_that "s6 bin: the copy in bin/ ran, without arguments" note s6-bin "# payload 0"
check_that "shell bin: argv[0] as typed" note shell-bin "# argv 0 binonly.elf"
check_that "shell bin: the argument as typed" note shell-bin "# argv 1 shtag"
check_that "s7 bin: argv[0] is the name asked for" note s7-bin "# argv 0 binonly.elf"
check_that "s7 bin: the argument arrives unchanged" note s7-bin "# argv 1 s7b"
check_that "only these programs ended: root pick.elf and bin/binonly.elf, never another bin/ copy" cmp -s "$OUT/ends.txt" "$OUT/ends-expected.txt"

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
finish program-lookup
