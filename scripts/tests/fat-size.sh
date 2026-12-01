#!/usr/bin/env bash
#
# The FAT16 driver (kernel/fs/fat/fat16.c) is the one kernel file compiled with -Os, so that the
# kernel fits in the sectors the boot sector loads. No QEMU; needs the outputs of make all.
#
#   object   the fat16.c compile command of the Makefile (make -n -B), run again here once with -O0
#            and once with -Os added at the end: the loadable sections of build/fs/fat/fat16.o
#            (names, types, sizes, alignment, bytes and relocations) are those of the -Os build, and
#            its code and loadable bytes are smaller than the -O0 build's
#   map      build/kernel.map: every .rodata.* input section (GCC puts merged strings in
#            .rodata.str1.1 when it optimizes) lies inside the output .rodata section, and no
#            .rodata.* output section exists next to it; the ones of fat16.o are among them
#   guard    in a scratch copy of the Makefile with the kernel objects, the kernel.bin recipe links
#            them with a .data padding object at the end: a kernel.bin of exactly KERNEL_SECTORS *
#            SECTOR_SIZE bytes is accepted, one byte more is refused and no kernel.bin is left
#   rebuild  in a scratch copy of the Makefile, the kernel sources and fat16.o, with fat16.o up to
#            date: after a change of the fat16.o recipe alone (-O1 added), one make of fat16.o
#            compiles it again with the new recipe
#   host -Os the host checks of the FAT code (fat-write, fat-cache, fat-cursor, fat-write-cursor,
#            fs-path, fat-chain, fat-entry, fat-lookup, fat-directory, file-read) run again with
#            HOST_OPT=-Os (host parts only), every check of theirs unchanged, and their host
#            binaries were compiled with -Os and nothing with -O0
#
# Needs python3, nasm and the cross tools of make. Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh   # only for check()

OUT=${RORTHOX_TEST_ROOT:-build/tests}/fat-size
rm -rf "$OUT"
mkdir -p "$OUT"
RESULTS="$OUT/results.txt"
: > "$RESULTS"
record() { echo "$1" >> "$RESULTS"; }   # check() greps these lines
for tool in python3 nasm i686-elf-gcc i686-elf-readelf i686-elf-objcopy; do
    command -v "$tool" > /dev/null || { echo "fat-size: $tool not found" >&2; exit 1; }
done
for f in build/fs/fat/fat16.o build/kernel.map bin/kernel.bin bin/os.bin build/config/rorthox-config.inc; do
    [ -f "$f" ] || { echo "fat-size: $f not found, run 'make all' first" >&2; exit 1; }
done
hash_before=$(sha256sum bin/os.bin bin/kernel.bin build/fs/fat/fat16.o | sha256sum)

# make without the jobserver or flags of a make this test may run under.
mk() { env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES make --no-print-directory "$@"; }

# loadable <object> <summary>: one line per allocated section (name, type, size, alignment,
# flags, SHA-256 of the bytes), then the relocations of those sections (offset, type, symbol).
loadable() {
    local obj="$1" sum="$2" name type size flags align
    : > "$sum"
    i686-elf-readelf -SW "$obj" | sed -n 's/^ *\[ *[0-9]*\] //p' |
        awk 'NF == 10 && $7 ~ /A/ { print $1, $2, $5, $7, $10 }' > "$sum.sections"
    while read -r name type size flags align; do
        if [ "$type" = PROGBITS ]; then
            i686-elf-objcopy -O binary --only-section="$name" "$obj" "$sum.bytes"
            echo "$name $type $((16#$size)) $flags $align $(sha256sum < "$sum.bytes" | cut -d' ' -f1)" >> "$sum"
        else
            echo "$name $type $((16#$size)) $flags $align" >> "$sum"
        fi
    done < "$sum.sections"
    i686-elf-readelf -rW "$obj" | awk -v alloc="$(awk '{ printf " .rel%s ", $1 }' "$sum.sections")" '
        /^Relocation section/ { name = $3; gsub(/\047/, "", name); keep = index(alloc, " " name " ") > 0
                                if (keep) print "relocations", name; next }
        keep && $1 ~ /^[0-9a-f]+$/ && NF >= 3 { $2 = ""; $4 = ""; print }' >> "$sum"
    rm -f "$sum.bytes" "$sum.sections"
}
# total <summary> [section]: sum of the sizes of the allocated sections (or of one of them).
total() { awk -v s="${2:-}" '$1 != "relocations" && NF >= 5 && (s == "" || $1 == s) { n += $3 } END { print n + 0 }' "$1"; }

echo "fat-size: build/fs/fat/fat16.o against -O0 and -Os builds of the same command"
recipe=$(mk -n -B ./build/fs/fat/fat16.o 2> "$OUT/recipe.log" | grep -F -- '-c ./kernel/fs/fat/fat16.c' || true)
echo "$recipe" > "$OUT/recipe.txt"
[ "$(grep -c -F -- '-o ./build/fs/fat/fat16.o' "$OUT/recipe.txt")" = 1 ] && record "one fat16.o compile command"
for level in O0 Os; do
    cmd=$(sed "s#-o ./build/fs/fat/fat16.o#-o $OUT/fat16-$level.o#" <<< "$recipe")
    if [ -n "$recipe" ] && bash -c "$cmd -$level" > "$OUT/fat16-$level.log" 2>&1; then
        loadable "$OUT/fat16-$level.o" "$OUT/fat16-$level.txt"
        record "-$level build compiled"
    fi
done
loadable build/fs/fat/fat16.o "$OUT/fat16-build.txt"
if [ -s "$OUT/fat16-Os.txt" ] && [ -s "$OUT/fat16-O0.txt" ]; then
    cmp -s "$OUT/fat16-build.txt" "$OUT/fat16-Os.txt" && record "fat16.o loadable sections = -Os build"
    cmp -s "$OUT/fat16-build.txt" "$OUT/fat16-O0.txt" || record "fat16.o loadable sections != -O0 build"
    text_build=$(total "$OUT/fat16-build.txt" .text); text_o0=$(total "$OUT/fat16-O0.txt" .text)
    all_build=$(total "$OUT/fat16-build.txt"); all_o0=$(total "$OUT/fat16-O0.txt")
    echo "fat16.o .text $text_build bytes (-O0 $text_o0), loadable $all_build bytes (-O0 $all_o0)" | tee -a "$OUT/sizes.txt"
    [ "$text_build" -gt 0 ] && [ "$text_build" -lt "$text_o0" ] && record "fat16.o .text smaller than -O0"
    [ "$all_build" -gt 0 ] && [ "$all_build" -lt "$all_o0" ] && record "fat16.o loadable bytes smaller than -O0"
    diff "$OUT/fat16-Os.txt" "$OUT/fat16-build.txt" > "$OUT/fat16-diff.txt" || head -n 6 "$OUT/fat16-diff.txt" | sed 's/^/  /'
fi
check "object: one fat16.o compile command in the Makefile"     "$RESULTS" "one fat16.o compile command" line
check "object: that command builds at -O0"                       "$RESULTS" "-O0 build compiled" line
check "object: that command builds at -Os"                       "$RESULTS" "-Os build compiled" line
check "object: fat16.o has the loadable sections of -Os"         "$RESULTS" "fat16.o loadable sections = -Os build" line
check "object: fat16.o is not the -O0 build"                     "$RESULTS" "fat16.o loadable sections != -O0 build" line
check "object: fat16.o code smaller than at -O0"                 "$RESULTS" "fat16.o .text smaller than -O0" line
check "object: fat16.o loadable bytes smaller than at -O0"       "$RESULTS" "fat16.o loadable bytes smaller than -O0" line

echo "fat-size: .rodata.* input sections in build/kernel.map"
awk '$1 ~ /^\.rodata\./ && $2 == "PROGBITS" { print $1 }' "$OUT/fat16-build.txt" > "$OUT/fat16-rodata.txt"
python3 -B - build/kernel.map "$OUT/fat16-rodata.txt" > "$OUT/map.txt" 2>&1 <<'EOF' || true
import re, sys
lines = open(sys.argv[1]).read().split("Linker script and memory map", 1)[-1].splitlines()
wanted = set(open(sys.argv[2]).read().split())
entry = re.compile(r"^( ?)(\.\S+)(?:\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+))?")
place = re.compile(r"^\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)")
outputs, inputs, current = {}, [], None
for i, line in enumerate(lines):
    m = entry.match(line)
    if not m:
        continue
    indent, name, addr, size = m.groups()
    if addr is None:
        n = place.match(lines[i + 1]) if i + 1 < len(lines) else None
        if not n:
            continue
        addr, size = n.groups()
    addr, size = int(addr, 16), int(size, 16)
    if indent:
        inputs.append((current, name, addr, size))
    else:
        current = name
        outputs[name] = (addr, size)
start, size = outputs.get(".rodata", (0, 0))
print("output .rodata 0x%x-0x%x" % (start, start + size))
for name in sorted(o for o in outputs if o.startswith(".rodata.")):
    print("output section %s outside .rodata" % name)
found = set()
for out, name, addr, length in inputs:
    if not name.startswith(".rodata."):
        continue
    found.add(name)
    inside = out == ".rodata" and start <= addr and addr + length <= start + size
    print("input %s 0x%x+0x%x in %s %s" % (name, addr, length, out, "inside" if inside else "OUTSIDE"))
print("rodata.* inputs: %d" % sum(1 for i in inputs if i[1].startswith(".rodata.")))
for name in sorted(wanted):
    print("fat16.o %s %s" % (name, "linked" if name in found else "missing"))
print("fat16.o rodata.* sections: %d" % len(wanted))
EOF
sed 's/^/  /' "$OUT/map.txt"
grep -q '^rodata\.\* inputs: [1-9]' "$OUT/map.txt" && record "map has .rodata.* inputs"
grep -q 'OUTSIDE\|outside \.rodata' "$OUT/map.txt" || record "no .rodata.* outside .rodata"
grep -q '^fat16\.o rodata\.\* sections: [1-9]' "$OUT/map.txt" && ! grep -q '^fat16\.o .* missing$' "$OUT/map.txt" &&
    record "fat16.o .rodata.* linked"
check "map: the kernel has .rodata.* input sections"             "$RESULTS" "map has .rodata.* inputs" line
check "map: all of them inside the output .rodata"               "$RESULTS" "no .rodata.* outside .rodata" line
check "map: the .rodata.* sections of fat16.o are linked there"  "$RESULTS" "fat16.o .rodata.* linked" line

echo "fat-size: the kernel size guard"
G="$OUT/guard"
mkdir -p "$G/kernel" "$G/scripts" "$G/build" "$G/bin"
cp -p Makefile config.mk "$G/"
cp -p kernel/linker.ld "$G/kernel/"
cp -p scripts/check-kernel-fpu.py "$G/scripts/"
cp -pr build/config "$G/build/"
files=$(mk -s --eval 'fat-size-files: ; @echo $(FILES)' fat-size-files)
keep=()
for f in $files; do
    mkdir -p "$G/$(dirname "$f")"
    cp -p "$f" "$G/$f"
    keep+=(-o "$f")   # never remade: the sources aren't in the copy
done
max=$(( $(sed -n 's/^%define KERNEL_SECTORS \([0-9]*\)$/\1/p' build/config/rorthox-config.inc) * 512 ))
# link <padding bytes> <tag>: kernel.bin from the objects plus a .data object of that many bytes,
# which the linker script places last in the file (its empty .text, which check-kernel-fpu.py
# wants, is byte-aligned so that it adds no fill to the kernel's .text).
link() {
    printf 'section .text align=1\nsection .data align=1\ntimes %d db 0x5a\n' "$1" > "$G/pad.asm"
    nasm -f elf -o "$G/build/pad.o" "$G/pad.asm"
    rm -f "$G/bin/kernel.bin"
    if mk -C "$G" "${keep[@]}" ./bin/kernel.bin FILES="$files ./build/pad.o" > "$OUT/guard-$2.log" 2>&1; then echo 0; else echo 1; fi
}
size_of() { if [ -f "$1" ]; then wc -c < "$1"; else echo none; fi; }
real=$(wc -c < bin/kernel.bin)
status=$(link 0 none); base=$(size_of "$G/bin/kernel.bin")
echo "  kernel.bin $real bytes, relinked without padding: $base (make status $status), limit $max"
[ "$status" = 0 ] && cmp -s "$G/bin/kernel.bin" bin/kernel.bin && record "relink same bytes"
if [ "$base" != none ] && [ "$base" -le "$max" ]; then
    status=$(link $((max - base)) limit); got=$(size_of "$G/bin/kernel.bin")
    echo "  padded to the limit: $got bytes (make status $status)"
    [ "$status" = 0 ] && [ "$got" = "$max" ] && record "limit accepted"
    status=$(link $((max - base + 1)) over); got=$(size_of "$G/bin/kernel.bin")
    echo "  one byte over: $got (make status $status)"
    [ "$status" != 0 ] && [ "$got" = none ] && grep -qF "error: kernel.bin is $((max + 1)) bytes but the bootloader loads only $max" "$OUT/guard-over.log" &&
        record "limit + 1 refused"
fi
check "guard: the copied objects link to kernel.bin's bytes"     "$RESULTS" "relink same bytes" line
check "guard: a kernel.bin of exactly the limit is accepted"     "$RESULTS" "limit accepted" line
check "guard: one byte more is refused, no kernel.bin left"      "$RESULTS" "limit + 1 refused" line

echo "fat-size: a changed fat16.o recipe rebuilds fat16.o"
R="$OUT/rebuild"
mkdir -p "$R/build/fs/fat"
cp -p Makefile config.mk "$R/"
cp -pr kernel "$R/"
[ ! -d include ] || cp -pr include "$R/"
cp -pr build/config "$R/build/"
cp -p build/fs/fat/fat16.o build/fs/fat/fat16.d "$R/build/fs/fat/"
# every copied output has to be newer than every copied source, whatever the checkout order was
# (CI checks the sources out after the build job made the outputs). The outputs all get the same
# fixed time, one year after the sources: touching them with the current time one by one made
# fat16.o older than a file it depends on whenever find reached it first on a busy machine.
find "$R/Makefile" "$R/config.mk" "$R/kernel" "$R/include" -exec touch -h -d @946684800 {} + 2> /dev/null || true
find "$R/build" -type f -exec touch -d @978307200 {} +
mk -C "$R" -q ./build/fs/fat/fat16.o > "$OUT/rebuild-before.log" 2>&1 && record "fat16.o up to date before"
[ -s "$OUT/rebuild-before.log" ] && sed 's/^/  rebuild-before: /' "$OUT/rebuild-before.log" | head -n 20 || true
sed '/-c \.\/kernel\/fs\/fat\/fat16\.c -o \.\/build\/fs\/fat\/fat16\.o$/ s/$/ -O1/' Makefile > "$R/Makefile"
[ "$(grep -c -- '-o ./build/fs/fat/fat16.o -O1$' "$R/Makefile")" = 1 ] && record "recipe changed"
if mk -C "$R" ./build/fs/fat/fat16.o > "$OUT/rebuild.log" 2>&1; then
    grep -q -- '-c ./kernel/fs/fat/fat16.c -o ./build/fs/fat/fat16.o -O1$' "$OUT/rebuild.log" && record "fat16.o compiled again"
    i686-elf-readelf --debug-dump=info "$R/build/fs/fat/fat16.o" > "$OUT/rebuild-info.txt" 2> /dev/null || true
    grep 'DW_AT_producer' "$OUT/rebuild-info.txt" | grep -q -- ' -O1 ' && record "new fat16.o built with the new recipe"
fi
check "rebuild: fat16.o is up to date in the copy"               "$RESULTS" "fat16.o up to date before" line
check "rebuild: only the fat16.o recipe changed"                 "$RESULTS" "recipe changed" line
check "rebuild: one make compiles fat16.c again"                 "$RESULTS" "fat16.o compiled again" line
check "rebuild: with the new recipe"                             "$RESULTS" "new fat16.o built with the new recipe" line

echo "fat-size: the host checks of the FAT code with HOST_OPT=-Os"
H="$OUT/optimized"
mkdir -p "$H"
for t in fat-write fat-cache fat-cursor fat-write-cursor fs-path fat-chain fat-entry fat-lookup fat-directory file-read; do
    if HOST_OPT=-Os HOST_ONLY=1 RORTHOX_TEST_ROOT="$H" bash "scripts/tests/$t.sh" > "$H/$t.log" 2>&1; then
        record "$t passed"
    else
        echo "  $t failed, see $H/$t.log"
        grep -E '^  FAIL|failed' "$H/$t.log" | head -n 8 | sed 's/^/  /' || true
    fi
    # Every compile unit of the host binaries says -Os, none -O0.
    producers=$(for b in "$H/$t"/*; do
        [ -f "$b" ] && [ -x "$b" ] && readelf --debug-dump=info "$b" 2> /dev/null | grep 'DW_AT_producer.*GNU C' || true
    done)
    [ -n "$producers" ] && ! grep -q -- ' -O0' <<< "$producers" && grep -q -- ' -Os' <<< "$producers" && record "$t built with -Os"
    check "host -Os: $t passed"                                  "$RESULTS" "$t passed" line
    check "host -Os: $t host binaries compiled with -Os"         "$RESULTS" "$t built with -Os" line
done

[ "$(sha256sum bin/os.bin bin/kernel.bin build/fs/fat/fat16.o | sha256sum)" = "$hash_before" ] &&
    record "build unchanged"
check "bin/os.bin, bin/kernel.bin and fat16.o not changed by the test" "$RESULTS" "build unchanged" line
if [ "$failures" -ne 0 ]; then
    echo "fat-size: $failures check(s) failed" >&2
    exit 1
fi
echo "fat-size: all checks passed"
