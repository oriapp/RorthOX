#!/usr/bin/env bash
#
# The programs in 0:/bin (ls, cat, echo, clear), started by bare name through the shell's PATH. Each
# program's exit status is the kernel's "# exit" line (0, or the negative error of the call that
# failed); what it shows is read from the screen once, at the shell's next "# ready shell", when
# nothing is being printed (the screen is the feature of these programs).
#
# A copy of bin/os.bin gets a directory t with a subdirectory sub, plain.txt, ro.txt (read-only), UP.ELF,
# text.txt (14 lines of 79 characters, 1,120 bytes: more than one print holds) and big.txt (a line, 100 x each followed by
# 40 NUL bytes, a last line: 4,122 bytes, so the NULs straddle the 4 KiB read). One session:
#   echo a b       status 0; a line "a b"
#   ls t           status 0; "sub/" in light blue, UP.ELF in light green, ro.txt in light grey, plain.txt in
#                  the default colour, no "." or ".."
#   ls bin         status 0; the four programs, in light green
#   cat t/text.txt t/big.txt   status 0; every line, in order, the NULs left out
#   ls missing     status -ENOENT      cat missing   status -ENOENT
#   clear          status 0; the screen is blank except the prompt on the first row
#   echo again     the shell still starts programs
# bin/os.bin must not change. The line formatting and the colour rules are in ls-format.sh.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=30 (per step)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
. ./scripts/qemu-lib.sh

host_begin coreutils
rm -f "$OUT"/*.bin "$OUT"/*.dir
ENOENT=$(awk '$1 == "#define" && $2 == "ENOENT" { print $3 }' include/rorthox/status.h)
LIGHT_BLUE=09 LIGHT_GREEN=0a LIGHT_GREY=07 DEFAULT=0f

# The files of the test image: text.txt rows "line NN " + a letter pattern, 79 characters each.
mkdir -p "$OUT/files"
: > "$OUT/text.want"
for n in $(seq -w 1 14); do
    row="line $n "
    while ((${#row} < 79)); do row+=$(printf '%x' $((${#row} % 16))); done
    echo "$row" >> "$OUT/text.want"
done
cp "$OUT/text.want" "$OUT/files/text.txt"
{
    printf 'first line\n'
    for _ in $(seq 100); do printf 'x'; head -c 40 /dev/zero; done
    printf '\nlast line\n'
} > "$OUT/files/big.txt"
echo "plain" > "$OUT/files/plain.txt"
cp "$OUT/files/plain.txt" "$OUT/files/ro.txt"
cp "$OUT/files/plain.txt" "$OUT/files/UP.ELF"
{ cat "$OUT/text.want"; echo "first line"; printf 'x%.0s' $(seq 80); echo; printf 'x%.0s' $(seq 20); echo; echo "last line"; } > "$OUT/cat.want"

IMAGE="$OUT/coreutils.bin"
cp bin/os.bin "$IMAGE"
mmd -i "$IMAGE" ::t ::t/sub
mcopy -i "$IMAGE" "$OUT/files/plain.txt" "$OUT/files/ro.txt" "$OUT/files/UP.ELF" "$OUT/files/text.txt" "$OUT/files/big.txt" ::t/
mattrib -i "$IMAGE" +r ::t/ro.txt

# step <tag> <command>: type the command at the shell, wait for the shell's next prompt (the program ended before
# it), take its exit status (of <command>'s first word + .elf, which the shell looks up in the PATH) and the screen.
step() {
    local tag="$1"
    qemu_running || return 0
    track_program "${2%% *}.elf"
    Q_STATUS=
    type_line "$2"
    if wait_shell "$RUN_TIMEOUT" && end_program 5; then
        screen_dump "$OUT/$tag.bin" && vga_to_text "$OUT/$tag.bin" > "$OUT/$tag.txt"
    fi
    echo "$tag ${Q_STATUS:-none}" >> "$OUT/statuses.txt"
}

# row_of <tag> <text>: the last screen row of step <tag> that is exactly <text>, or -1.
row_of() {
    awk -v t="$2" '$0 == t { r = NR - 1 } END { print (r == "") ? -1 : r }' "$OUT/$1.txt" 2> /dev/null || echo -1
}

# row_shows <tag> <text> <attribute>: the row <text> is on, in that colour in every cell of the text.
row_shows() {
    local r
    r=$(row_of "$1" "$2")
    [ "$r" -ge 0 ] && [ "$(vga_cells "$OUT/$1.bin" "$r" 0 ${#2})" = "$(vga_expect "$3" "$2")" ]
}

status_of() { awk -v t="$1" '$1 == t { print $2 }' "$OUT/statuses.txt"; }

: > "$OUT/statuses.txt"
qemu_start "$IMAGE" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    step echo "echo a b"
    step ls "ls t"
    step lsbin "ls bin"
    step lsroot "ls"
    step cat "cat t/text.txt t/big.txt"
    step lsmissing "ls missing"
    step catmissing "cat missing"
    step clear "clear"
    step again "echo again"
fi
qemu_stop || true
check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent

check_that "echo, ls, cat and clear exit with status 0" test \
    "$(status_of echo) $(status_of ls) $(status_of lsbin) $(status_of lsroot) $(status_of cat) $(status_of clear) $(status_of again)" = "0 0 0 0 0 0 0"
check_that "ls of a missing directory exits with -ENOENT" test "$(status_of lsmissing)" = "-$ENOENT"
check_that "cat of a missing file exits with -ENOENT" test "$(status_of catmissing)" = "-$ENOENT"

check_that "echo a b: the line \"a b\"" test "$(row_of echo 'a b')" -ge 0
check_that "ls t: the directory sub/ in light blue" row_shows ls "sub/" $LIGHT_BLUE
check_that "ls t: a program in light green, whatever the case of its name" row_shows ls "UP.ELF" $LIGHT_GREEN
check_that "ls t: a read-only file in light grey" row_shows ls "ro.txt" $LIGHT_GREY
check_that "ls t: a plain file in the default colour" row_shows ls "plain.txt" $DEFAULT
check_that "ls t: no entry for . and .." test "$(row_of ls sub/)" -ge 0 -a \
    "$(row_of ls ./)$(row_of ls ../)$(row_of ls .)$(row_of ls ..)" = "-1-1-1-1"
check_that "ls without an argument lists the current directory: bin/ in light blue" row_shows lsroot "bin/" $LIGHT_BLUE
for program in cat clear echo ls; do
    check_that "ls bin: $program.elf in light green" row_shows lsbin "$program.elf" $LIGHT_GREEN
done

first=$(row_of cat "$(head -n 1 "$OUT/text.want")")
if [ "$first" -ge 0 ]; then sed -n "$((first + 1)),$((first + $(wc -l < "$OUT/cat.want")))p" "$OUT/cat.txt" > "$OUT/cat.got"; else : > "$OUT/cat.got"; fi
check_that "cat: both files, every line in order, the NUL bytes left out" cmp -s "$OUT/cat.got" "$OUT/cat.want"

# After clear: the prompt on the first row, every other row blank.
check_that "clear: nothing but the prompt on the first row" test -f "$OUT/clear.txt" -a \
    "$(awk 'NR > 1 && NF { n++ } END { print n + 0 }' "$OUT/clear.txt" 2> /dev/null || echo 1)" = 0 -a \
    "$(sed -n 1p "$OUT/clear.txt" 2> /dev/null | wc -c)" -gt 1

check_image_unchanged
finish coreutils
