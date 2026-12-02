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
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh
host_begin fat-vfat-name
rm -rf "$OUT/fixtures"

echo "fat-vfat-name: fixtures"
if python3 -B scripts/tests/lib/vfat-name-fixtures.py "$OUT/fixtures" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built, mtools agrees with the packed names" "$OUT/fixtures.txt" "built" line

echo "fat-vfat-name: host check"
host_check name $HOST_UBSAN -- scripts/tests/host/fat-vfat-name.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/fs/fat/vfat.c -- "$OUT/fixtures"
check "host check: every part passed" "$HOST_LOG" "fat-vfat-name host check: 0 of 5 parts failed" line
host_cases "host check" checks codec choose readfail rewalk capacity

echo "fat-vfat-name: fsck.fat"
[ -s "$OUT/fixtures/fsck.txt" ] || echo "missing.img	0" > "$OUT/fixtures/fsck.txt"
while IFS=$'\t' read -r image clusters; do
    fsck_clean "fsck.fat: $image is clean" "$OUT/fixtures/$image" "$clusters" "$OUT/fsck-${image%.img}.log"
done < "$OUT/fixtures/fsck.txt"

host_end
