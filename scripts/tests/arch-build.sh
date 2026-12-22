#!/usr/bin/env bash
#
# make ARCH=x86_64 builds an x86-64 kernel, its programs and a disk image. No QEMU (long-mode.sh
# boots it). In a copy of the tracked files:
#   kernel    a fresh tree's make ARCH=x86_64 all gives an ELF64 x86-64 kernel.elf whose entry and
#             _start are at KERNEL_LOAD_ADDRESS (.boot32, linked at its physical address) and whose
#             other allocated sections are all in the top 2 GiB, but for the bootstrap page tables
#             (.boot32.bss, also at their physical address)
#   programs  every program in that os.bin is an ELF64 x86-64 executable
#   tree      in that tree make ARCH=i686 all builds an ELF32 kernel and os.bin into out/i686/test/,
#             and make without ARCH still builds the x86-64 kernel
#   fpu scan  scripts/check-kernel-fpu.py passes an x86-64 object of integer code and refuses one
#             with a movaps
#
# Needs nasm, mtools and the x86_64-elf cross tools.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh   # check()

OUT=${RORTHOX_TEST_ROOT:-build/tests}/arch-build
rm -rf "$OUT"
mkdir -p "$OUT/tree" "$OUT/programs"
OUT=$(cd "$OUT" && pwd)
TREE="$OUT/tree"
for tool in x86_64-elf-gcc x86_64-elf-nm x86_64-elf-objdump nasm mcopy; do
    command -v "$tool" > /dev/null || { echo "arch-build: $tool not found" >&2; exit 1; }
done
git ls-files -z | tar --null -T - -cf - | tar -xf - -C "$TREE"
RESULTS="$OUT/results.txt"
: > "$RESULTS"
record() { echo "$1" >> "$RESULTS"; }   # check() greps these lines
mk() { (cd "$TREE" && env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES -u ARCH make "$@"); }

# elf_is <file> <what>: the file's ELF header says ELF64 (class 2), little endian, x86-64 (62),
# and, for what=kernel, every allocated section is .boot32 at KERNEL_LOAD_ADDRESS, .boot32.bss below 4 GiB
# or in the top 2 GiB.
elf_is() {
    python3 - "$@" <<'PY'
import struct, sys
data = open(sys.argv[1], 'rb').read()
ok = data[:4] == b'\x7fELF' and data[4] == 2 and data[5] == 1 and struct.unpack_from('<H', data, 18)[0] == 62
if ok and sys.argv[2] == 'kernel':
    shoff, = struct.unpack_from('<Q', data, 40)
    entsize, count, names = struct.unpack_from('<HHH', data, 58)
    sections = [struct.unpack_from('<IIQQQQ', data, shoff + i * entsize) for i in range(count)]
    strtab = sections[names][4]
    name = lambda s: data[strtab + s[0]:data.index(b'\0', strtab + s[0])].decode()
    load = int(sys.argv[3], 0)
    for s in sections:
        if s[2] & 2:   # SHF_ALLOC
            if name(s) == '.boot32':
                ok &= s[3] == load
            elif name(s) == '.boot32.bss':
                ok &= load < s[3] < 0x100000000
            else:
                ok &= s[3] >= 0xFFFFFFFF80000000
    ok &= struct.unpack_from('<Q', data, 24)[0] == load
sys.exit(0 if ok else 1)
PY
}

echo "arch-build: make ARCH=x86_64 all in a fresh tree"
if mk -s -j"$(nproc)" ARCH=x86_64 all > "$OUT/make.log" 2>&1; then record built; else tail -20 "$OUT/make.log"; fi
check "make ARCH=x86_64 all builds kernel, programs and os.bin" "$RESULTS" built line
load=$(sed -n 's/^#define RORTHOX_KERNEL_LOAD_ADDRESS //p' "$TREE/build/config/rorthox-config.h" 2> /dev/null || true)
echo "# kernel.bin $(wc -c < "$TREE/bin/kernel.bin" 2> /dev/null || echo none) bytes"
elf_is "$TREE/build/kernel.elf" kernel "${load:-0}" && record kernel
start=$(x86_64-elf-nm "$TREE/build/kernel.elf" 2> /dev/null | awk '$3 == "_start" { print $1 }' || true)
[ -n "$start" ] && [ $((16#$start)) = $((${load:-0})) ] && record start
check "kernel.elf: ELF64 x86-64, entry and .boot32 at the load address, the rest in the top 2 GiB" "$RESULTS" kernel line
check "kernel.elf: _start is at the load address" "$RESULTS" start line

mcopy -s -n -i "$TREE/bin/os.bin" '::*' "$OUT/programs/" 2> /dev/null || true
count=0 bad=0
while IFS= read -r program; do
    count=$((count + 1))
    elf_is "$program" program || { bad=$((bad + 1)); echo "# not ELF64 x86-64: $program"; }
done < <(find "$OUT/programs" -name '*.elf')
echo "# $count programs in os.bin"
[ "$count" -gt 0 ] && [ "$bad" = 0 ] && record programs
check "os.bin: every program is ELF64 x86-64" "$RESULTS" programs line

echo "arch-build: make ARCH=i686 all in that tree, then make all"
if mk -s -j"$(nproc)" ARCH=i686 all > "$OUT/make-i686.log" 2>&1 && [ -s "$TREE/out/i686/test/bin/os.bin" ] &&
    [ "$(od -An -tx1 -j4 -N1 "$TREE/out/i686/test/build/kernel.elf")" = " 01" ]; then
    record "other arch"
else
    tail -20 "$OUT/make-i686.log"
fi
if mk -s -j"$(nproc)" all > "$OUT/make-tree.log" 2>&1 && elf_is "$TREE/build/kernel.elf" kernel "${load:-0}"; then
    record "tree arch"
else
    tail -20 "$OUT/make-tree.log"
fi
check "ARCH=i686 in that tree builds an ELF32 kernel and os.bin into out/i686/test/" "$RESULTS" "other arch" line
check "the tree stays x86-64: make without ARCH builds the x86-64 kernel" "$RESULTS" "tree arch" line

printf 'section .text\nmov rax, rbx\nret\n' > "$OUT/integer.asm"
printf 'section .text\nmovaps xmm0, xmm1\nret\n' > "$OUT/movaps.asm"
nasm -f elf64 -o "$OUT/integer.o" "$OUT/integer.asm"
nasm -f elf64 -o "$OUT/movaps.o" "$OUT/movaps.asm"
fpu_scan() { OBJDUMP=x86_64-elf-objdump python3 scripts/check-kernel-fpu.py "$1" > "$OUT/fpu-$(basename "$1").log" 2>&1; }
fpu_scan "$OUT/integer.o" && record "fpu clean"
if ! fpu_scan "$OUT/movaps.o" && grep -q movaps "$OUT/fpu-movaps.o.log"; then record "fpu movaps"; fi
check "check-kernel-fpu.py passes an x86-64 object of integer code" "$RESULTS" "fpu clean" line
check "check-kernel-fpu.py refuses an x86-64 object with movaps" "$RESULTS" "fpu movaps" line

tap_end arch-build
