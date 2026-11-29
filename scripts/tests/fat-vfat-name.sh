#!/usr/bin/env bash
#
# VFAT names, write side (nothing writes a name yet): the pure pieces that will. Host checks of
# the real vfat.c and fat16.c on the image disk model (scripts/tests/host/fat-image.c), built with
# AddressSanitizer and UndefinedBehaviorSanitizer (any report fails the check).
#
# The expected values come from scripts/tests/lib/vfat-name-fixtures.py, not from the kernel:
# mtools stores each name in a fresh image, the script checks the alias and the long-name entries
# mtools wrote against its own packed ones (and fsck.fat -n finds the largest-directory image
# clean), then hands the host check the names, the packed entries and the images it packed.
#
# scripts/tests/host/fat-vfat-name.c checks:
#   - aliases: direct uppercase 8.3, lower/mixed case with a long name and no tail, the last dot
#     being the extension dot, spaces and extra dots dropped, + , ; = [ ] mapped to '_', extensions
#     cut at three, ~1 for the rest; candidates ~1 to ~999999 and what is not a candidate;
#   - long-name entries of 13, 26 and 255 characters equal the packed ones byte for byte (ordinals,
#     LAST flag, checksum, UCS-2, NUL then 0xFFFF padding), an output one byte short is refused and
#     untouched, the decoder gives the name back, the checksum known answers (0x65, 0x66);
#   - collisions in both namespaces: live short entries, long names with other aliases, deleted
#     records, a volume label, a long name in front of a label; an untailed alias that is taken
#     is -EISTKN; every allocation and every disk read failing gives an error, outputs untouched,
#     nothing left allocated;
#   - the bitmap: one allocation of 16,385 bytes for the largest directory (65,536 slots) with
#     guard pages on either side, none for a direct name, and -EIO before any allocation for a
#     directory already bigger.
#
# Env: HOST_CC=cc   HOST_OPT=-O0 (the host check's optimization)   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
HOST_OPT="${HOST_OPT:--O0}"
. ./scripts/qemu-lib.sh   # only for check() and finish()
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/fat-vfat-name
mkdir -p "$OUT"
[ -f bin/os.bin ] || { echo "fat-vfat-name: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$OUT/fixtures"
rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log

echo "fat-vfat-name: fixtures"
if python3 -B scripts/tests/lib/vfat-name-fixtures.py "$OUT/fixtures" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built, mtools agrees with the packed names" "$OUT/fixtures.txt" "built" line

echo "fat-vfat-name: host check"
status="not built"
if "$HOST_CC" -std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -w \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I kernel -I build/config -I scripts/tests/host scripts/tests/host/fat-vfat-name.c \
        scripts/tests/host/fat-image.c scripts/tests/host/kalloc.c \
        kernel/fs/pparser.c kernel/fs/file.c kernel/fs/fat/vfat.c kernel/disk/streamer.c \
        kernel/string/string.c kernel/memory/memory.c \
        -o "$OUT/host-name" > "$OUT/host-name-build.log" 2>&1; then
    if ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 \
            "$OUT/host-name" "$OUT/fixtures" > "$OUT/host-name.log" 2>&1; then status=0; else status=$?; fi
    sed 's/^/  /' "$OUT/host-name.log"
else
    echo "  host build failed, see $OUT/host-name-build.log"
    head -n 10 "$OUT/host-name-build.log" | sed 's/^/  /' || true
fi
echo "exit=$status" > "$OUT/host-name-status.txt"
check "host check built and exited with status 0" "$OUT/host-name-status.txt" "exit=0" line
check "host check: every part passed" "$OUT/host-name.log" "fat-vfat-name host check: 0 of 5 parts failed" line
for p in codec choose readfail rewalk capacity; do
    grep -E "^  $p: [1-9][0-9]* checks, 0 failed$" "$OUT/host-name.log" > /dev/null 2>&1 && echo "$p ran" >> "$OUT/parts.txt" || true
    check "host check: $p" "$OUT/parts.txt" "$p ran" line
done

echo "fat-vfat-name: fsck.fat"
[ -s "$OUT/fixtures/fsck.txt" ] || echo "missing.img	0" > "$OUT/fixtures/fsck.txt"
while IFS=$'\t' read -r image clusters; do
    fsck_clean "fsck.fat: $image is clean" "$OUT/fixtures/$image" "$clusters" "$OUT/fsck-${image%.img}.log"
done < "$OUT/fixtures/fsck.txt"

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
if [ "$failures" -ne 0 ]; then
    echo "fat-vfat-name: $failures check(s) failed" >&2
    exit 1
fi
echo "fat-vfat-name: all checks passed"
