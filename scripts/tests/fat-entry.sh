#!/usr/bin/env bash
#
# A FAT16 entry that isn't a data cluster must never be used as one: 0 and 1, values beyond the BPB
# cluster limit (including 0xFFF0-0xFFF6), the bad cluster mark 0xFFF7 and the end of chain marks 0xFFF8-0xFFFF end a read
# that needs another cluster with -EIO. A failed read of the FAT itself ends it with that read's
# own error (the error used to be taken as the next cluster). FAT12's marks 0xFF0-0xFFF are
# ordinary FAT16 clusters.
#
# The test image is the legacy layout (scripts/tests/lib/legacy-fat-image.py history: 64 KiB
# clusters, BPB cluster limit 61030), whatever layout bin/os.bin has, with pair.bin (2 clusters)
# and four.bin (4 clusters) of pattern bytes added by mtools. Host check
# (scripts/tests/host/fat-entry.c): the real file.c, pparser.c, fat16.c and streamer.c read
# them, with pair.bin's first link changed to each value and with each FAT read of four.bin
# failing in turn; besides fread()'s result, every seek and sector read is checked, because a
# value used as a cluster can end in the same -EIO further on.
# The same values as a file's first cluster must be refused before any disk access (fat-entry.c
# includes fat16.c to call that check directly).
# bin/os.bin must not change.
#
# Env: HOST_CC=cc
#      HOST_OPT=-O0 (the host check's optimization)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
host_begin fat-entry
rm -f "$OUT"/*.bin

python3 -B scripts/tests/lib/legacy-fat-image.py history "$OUT/fat-entry.bin" > "$OUT/legacy.txt"
$FATIMG info "$OUT/fat-entry.bin" > "$OUT/geometry.txt"
. "$OUT/geometry.txt"
python3 - "$OUT" "$cluster_bytes" <<'PY'
import sys
out, cluster = sys.argv[1], int(sys.argv[2])
for name, size, seed in (('pair.bin', cluster + 777, 13), ('four.bin', 3 * cluster + 99, 37)):
    data = bytes(((i * seed) ^ (i >> 8) ^ (i >> 16) ^ seed) & 0xFF for i in range(size))
    open('%s/%s' % (out, name), 'wb').write(data)
PY
mcopy -i "$OUT/fat-entry.bin" "$OUT/pair.bin" "$OUT/four.bin" ::
pair_chain=$($FATIMG entry "$OUT/fat-entry.bin" pair.bin | sed -n 's/^chain=//p')
four_chain=$($FATIMG entry "$OUT/fat-entry.bin" four.bin | sed -n 's/^chain=//p')
echo "  pair.bin $pair_chain, four.bin $four_chain"
check_that "fixture: pair.bin has 2 clusters, four.bin 4" \
    test "$(echo "$pair_chain" | tr ',' '\n' | wc -l)" -eq 2 -a "$(echo "$four_chain" | tr ',' '\n' | wc -l)" -eq 4

echo "fat-entry: host check of FAT16 entry values"
host_check check -Wl,--wrap=diskstreamer_seek -- scripts/tests/host/fat-entry.c kernel/fs/fat/vfat.c scripts/tests/host/fat-host.c \
    "${HOST_BASE_FILES[@]}" -- "$OUT/fat-entry.bin" "$OUT/pair.bin" "$OUT/four.bin"
check "host check: all 58 entry cases passed" "$HOST_LOG" "fat-entry host check: 0 of 58 cases failed" line

host_end
