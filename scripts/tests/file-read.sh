#!/usr/bin/env bash
#
# fread() must move the file position by what it read, stop at the end of the file, count only
# whole items, and take each cluster's bytes from the cluster chain; elf_load() must not take a
# short read for a whole file.
#
# The test image is the legacy layout (scripts/tests/lib/legacy-fat-image.py history: 64 KiB
# clusters), whatever layout bin/os.bin has, with pat.bin (3 clusters and 333 bytes of pattern; its
# second cluster is moved by scripts/tests/lib/fatimg.py, so the chain jumps and the cluster after
# the first one on disk is filled with 0xDB), small.bin (5000 bytes), empty.bin (0 bytes), huge.bin
# (size field set to 0xFFFFFFF0), far.bin (first cluster set to 0xFF00) and a directory "dir".
#
# Host check (scripts/tests/host/file-read.c): the real file.c, pparser.c, fat16.c and streamer.c
# read these files in small steps, past the end, with a failing sector, across the moved
# cluster, and at positions that don't fit an int; see that file for the cases.
# scripts/tests/elf-unwind.sh covers the short-read cases of elf_load(). There is no file read
# syscall, so there is no QEMU part: the fatchain.elf and blank.elf launches of the other tests
# read whole files through the same code. bin/os.bin must not change.
#
# Env: HOST_CC=cc
#      HOST_OPT=-O0 (the host check's optimization)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
host_begin file-read
rm -f "$OUT"/*.bin

IMG="$OUT/file-read.img"
rm -f "$IMG"
python3 -B scripts/tests/lib/legacy-fat-image.py history "$IMG" > "$OUT/legacy.txt"
$FATIMG info "$IMG" > "$OUT/geometry.txt"
. "$OUT/geometry.txt"
python3 - "$OUT" "$cluster_bytes" <<'PY'
import sys
out, cluster = sys.argv[1], int(sys.argv[2])
def pattern(size, seed):
    return bytes(((i * seed) ^ (i >> 7) ^ (i >> 13) ^ seed) & 0xFF for i in range(size))
open(out + '/pat.bin', 'wb').write(pattern(3 * cluster + 333, 37))
open(out + '/small.bin', 'wb').write(pattern(5000, 53))
open(out + '/empty.bin', 'wb').write(b'')
open(out + '/huge.bin', 'wb').write(pattern(100, 61))
open(out + '/far.bin', 'wb').write(pattern(100, 67))
PY
for f in pat.bin small.bin empty.bin huge.bin far.bin; do
    mcopy -i "$IMG" "$OUT/$f" ::
done
mmd -i "$IMG" ::dir
{
    $FATIMG relocate "$IMG" pat.bin 1 | sed -n 's/^chain=/pat.bin chain=/p'
    $FATIMG set-size "$IMG" huge.bin 0xFFFFFFF0 > /dev/null
    $FATIMG set-cluster "$IMG" far.bin 0xFF00 > /dev/null
    for f in pat.bin small.bin empty.bin; do
        mcopy -n -i "$IMG" "::$f" "$OUT/readback-$f"
        cmp -s "$OUT/readback-$f" "$OUT/$f" && echo "$f reads back unchanged"
    done
    $FATIMG slots "$IMG" | grep -c ' used ' | sed 's/^/root entries=/'
} > "$OUT/fixture.txt" 2>&1 || true
sed -n 's/^pat.bin chain=/  pat.bin chain: /p' "$OUT/fixture.txt"
check "fixture: pat.bin reads back unchanged"   "$OUT/fixture.txt" "pat.bin reads back unchanged" line
check "fixture: small.bin reads back unchanged" "$OUT/fixture.txt" "small.bin reads back unchanged" line
check "fixture: empty.bin reads back unchanged" "$OUT/fixture.txt" "empty.bin reads back unchanged" line
check "fixture: pat.bin's chain was moved"      "$OUT/fixture.txt" "pat.bin chain="

echo "file-read: host check of fread"
host_check check -Wl,--wrap=diskstreamer_seek -- scripts/tests/host/file-read.c scripts/tests/host/fat-host.c "${HOST_BASE_FILES[@]}" \
    kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- "$IMG" "$OUT/pat.bin" "$OUT/small.bin"
check "host check: every fread case passed"  "$HOST_LOG"  "file-read host check: 0 of 12 cases failed" line

host_end
