#!/usr/bin/env bash
#
# The kernel has to fit in the sectors the boot sector loads, and the FAT16 driver
# (kernel/fs/fat/fat16.c) is built with -Os to help with that. No QEMU; needs the outputs of make all.
#
#   guard    in a scratch copy of the Makefile with the kernel objects, the kernel.bin recipe links
#            them with a .data padding object at the end: a kernel.bin of exactly KERNEL_SECTORS *
#            SECTOR_SIZE bytes is accepted, one byte more is refused and no kernel.bin is left
#   host -Os the host checks of the FAT code (fat-write, fat-cache, fat-cursor, fat-write-cursor,
#            fs-path, fat-chain, fat-entry, fat-lookup, fat-directory, file-read) run again with
#            HOST_OPT=-Os (host parts only), every check of theirs unchanged, and their host
#            binaries were compiled with -Os and nothing with -O0
#
# Needs nasm and the cross tools of make. Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh   # check()

OUT=${RORTHOX_TEST_ROOT:-build/tests}/fat-size
. ./scripts/tests/lib/config-fixture.sh
rm -rf "$OUT"
mkdir -p "$OUT"
RESULTS="$OUT/results.txt"
: > "$RESULTS"
record() { echo "$1" >> "$RESULTS"; }   # check() greps these lines
for tool in nasm i686-elf-gcc readelf; do
    command -v "$tool" > /dev/null || { echo "fat-size: $tool not found" >&2; exit 1; }
done
for f in bin/kernel.bin bin/os.bin build/config/rorthox-config.inc; do
    [ -f "$f" ] || { echo "fat-size: $f not found, run 'make all' first" >&2; exit 1; }
done
hash_before=$(sha256sum bin/os.bin bin/kernel.bin | sha256sum)

# make without the jobserver or flags of a make this test may run under.
mk() { env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES make --no-print-directory "$@"; }

echo "fat-size: the kernel size guard"
G="$OUT/guard"
build_tree_copy "$G"
mkdir -p "$G/build" "$G/bin"
cp -pr build/config "$G/build/"
files=$(mk -s --eval 'fat-size-files: ; @echo $(FILES)' fat-size-files)
keep=()
for f in $files; do
    mkdir -p "$G/$(dirname "$f")"
    cp -p "$f" "$G/$f"
    keep+=(-o "$f")   # never remade: the sources aren't in the copy
done
cfg() { sed -n "s/^%define $1 \([0-9]*\)\$/\1/p" build/config/rorthox-config.inc; }
max=$(( $(cfg KERNEL_SECTORS) * $(cfg SECTOR_SIZE) ))
# link <padding bytes> <tag>: kernel.bin from the objects plus a .data object of that many bytes,
# which the linker script places last in the file (its empty .text, which check-kernel-fpu.py
# wants, is byte-aligned so that it adds no fill to the kernel's .text).
link() {
    printf 'section .text align=1\nsection .data align=1\ntimes %d db 0x5a\n' "$1" > "$G/pad.asm"
    nasm -f elf -o "$G/build/pad.o" "$G/pad.asm"
    if [ "$2" != over ]; then rm -f "$G/bin/kernel.bin"; fi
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
    [ "$status" != 0 ] && [ "$got" = none ] && record "limit + 1 refused"
fi
check "guard: the copied objects link to kernel.bin's bytes"     "$RESULTS" "relink same bytes" line
check "guard: a kernel.bin of exactly the limit is accepted"     "$RESULTS" "limit accepted" line
check "guard: one byte more is refused, no kernel.bin left"      "$RESULTS" "limit + 1 refused" line

# An allocated orphan would otherwise extend objcopy's binary into unmapped or .bss space.
printf 'section .text align=1\nsection .rogue progbits alloc align=1\ndb 0x5a\n' > "$G/orphan.asm"
nasm -f elf32 -o "$G/build/orphan.o" "$G/orphan.asm"
rm -f "$G/bin/kernel.bin" "$G/build/kernel.elf"
if ! mk -C "$G" "${keep[@]}" ./bin/kernel.bin FILES="$files ./build/orphan.o" > "$OUT/orphan.log" 2>&1 &&
    grep -Eq 'unscanned allocated section|unexpected allocated kernel sections' "$OUT/orphan.log" &&
    [ ! -f "$G/bin/kernel.bin" ]; then
    record 'orphan refused'
fi
# Directly link the same fixture without the prelink FPU section scanner, to
# exercise the final ELF guard rather than relying on an earlier refusal.
if (cd "$G" && i686-elf-ld -g -relocatable $files ./build/orphan.o -o build/orphan-full.o &&
    i686-elf-gcc -Wl,-L,build/config -T kernel/arch/i686/linker.ld -ffreestanding -nostdlib \
        build/orphan-full.o -o build/orphan.elf) > "$OUT/orphan-elf.log" 2>&1 &&
    ! python3 scripts/check-kernel-sections.py "$G/build/orphan.elf" > "$OUT/orphan-check.log" 2>&1; then
    record 'orphan ELF refused'
fi
check "guard: allocated orphan is rejected by the ELF check" "$RESULTS" 'orphan ELF refused' line
check "guard: an allocated orphan cannot enter the flat kernel" "$RESULTS" 'orphan refused' line

# Executable orphan sections pass the prelink scan but fail the ELF section check.
# Retrying the identical command must relink and fail, never objcopy the rejected ELF.
printf 'section .init.text progbits alloc exec align=1\nret\n' > "$G/late-orphan.asm"
nasm -f elf32 -o "$G/build/late-orphan.o" "$G/late-orphan.asm"
rm -f "$G/bin/kernel.bin" "$G/build/kernel.elf"
late_files="$files ./build/late-orphan.o"
if ! mk -C "$G" "${keep[@]}" ./bin/kernel.bin FILES="$late_files" > "$OUT/late-orphan-first.log" 2>&1 &&
    grep -q 'unexpected allocated kernel sections: .init.text' "$OUT/late-orphan-first.log" &&
    [ ! -f "$G/build/kernel.elf" ] &&
    ! mk -C "$G" "${keep[@]}" ./bin/kernel.bin FILES="$late_files" > "$OUT/late-orphan-second.log" 2>&1 &&
    grep -q 'unexpected allocated kernel sections: .init.text' "$OUT/late-orphan-second.log" &&
    [ ! -f "$G/build/kernel.elf" ] && [ ! -f "$G/bin/kernel.bin" ]; then
    record 'rejected ELF stays rejected'
fi
check "guard: rejected ELF cannot be reused on the next make" "$RESULTS" 'rejected ELF stays rejected' line

printf 'section .text align=1\nsection .bss align=1\nresb 1048576\n' > "$G/overlap.asm"
nasm -f elf32 -o "$G/build/overlap.o" "$G/overlap.asm"
rm -f "$G/bin/kernel.bin" "$G/build/kernel.elf"
if ! mk -C "$G" "${keep[@]}" ./bin/kernel.bin FILES="$files ./build/overlap.o" > "$OUT/overlap.log" 2>&1 &&
    grep -q '.bss overlaps the boot stack' "$OUT/overlap.log" &&
    [ ! -f "$G/bin/kernel.bin" ]; then
    record 'stack overlap refused'
fi
check "guard: .bss cannot overlap the boot stack" "$RESULTS" 'stack overlap refused' line

echo "fat-size: the host checks of the FAT code with HOST_OPT=-Os"
H="$OUT/optimized"
mkdir -p "$H"
for t in fat-write fat-cache fat-cursor fat-write-cursor fs-path fat-chain fat-entry fat-lookup fat-directory file-read; do
    if HOST_OPT=-Os HOST_ONLY=1 RORTHOX_TEST_ROOT="$H" bash "scripts/tests/$t.sh" > "$H/$t.log" 2>&1; then
        record "$t passed"
    else
        echo "  $t failed, see $H/$t.log"
        grep -E '^not ok|failed' "$H/$t.log" | head -n 8 | sed 's/^/  /' || true
    fi
    # Every compile unit of the host binaries says -Os, none -O0.
    producers=$(for b in "$H/$t"/*; do
        [ -f "$b" ] && [ -x "$b" ] && readelf --debug-dump=info "$b" 2> /dev/null | grep 'DW_AT_producer.*GNU C' || true
    done)
    [ -n "$producers" ] && ! grep -q -- ' -O0' <<< "$producers" && grep -q -- ' -Os' <<< "$producers" && record "$t built with -Os"
    check "host -Os: $t passed"                                  "$RESULTS" "$t passed" line
    check "host -Os: $t host binaries compiled with -Os"         "$RESULTS" "$t built with -Os" line
done

[ "$(sha256sum bin/os.bin bin/kernel.bin | sha256sum)" = "$hash_before" ] && record "build unchanged"
check "bin/os.bin and bin/kernel.bin not changed by the test"    "$RESULTS" "build unchanged" line
tap_end fat-size
