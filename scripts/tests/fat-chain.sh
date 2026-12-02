#!/usr/bin/env bash
#
# Files of more than one cluster must follow their FAT chain: entry N of the first FAT is at
# byte reserved sectors * sector size + 2 * N (the position used to be multiplied instead).
#
# The test image is a copy of bin/os.bin with three files added by mtools: chain.bin and frag.bin
# (pattern bytes, 4 clusters each) and programs/fatchain (fatchain.elf, 200 KiB of pattern words
# in .rodata). scripts/tests/lib/fatimg.py then moves the second and third clusters of frag.bin
# and fatchain.elf to free clusters further on (both FAT copies, old clusters filled with 0xDB),
# so their chains jump forward and back; mtools must still read them back unchanged.
#
# Host check (scripts/tests/host/fat-chain.c): the real file.c, pparser.c, fat16.c and
# streamer.c read each file with one fread() from position 0; every byte must match, and every
# FAT position fat16.c seeks to must be the BPB formula's entry of a chain cluster.
# QEMU: fatchain.elf must start and find every pattern word, and blank.elf must start afterwards.
# bin/os.bin must not change.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=60
#      HOST_OPT=-O0 (the host check's optimization)   HOST_ONLY=1 (stop after the host check)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

PROGRAM=programs/fatchain/build/fatchain.elf
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
host_begin fat-chain "$PROGRAM"
rm -f "$OUT"/*.bin "$OUT"/*.elf

# Pattern files of 4 clusters (the last one partly used), different for each file.
$FATIMG info bin/os.bin > "$OUT/geometry.txt"
. "$OUT/geometry.txt"
python3 - "$OUT" "$cluster_bytes" <<'EOF'
import sys
out, cluster = sys.argv[1], int(sys.argv[2])
size = 3 * cluster + 333
for name, seed in (('chain.bin', 11), ('frag.bin', 29)):
    data = bytes(((i * seed) ^ (i >> 8) ^ (i >> 16) ^ seed) & 0xFF for i in range(size))
    open('%s/%s' % (out, name), 'wb').write(data)
EOF

cp bin/os.bin "$OUT/fat-chain.bin"
for f in "$OUT/chain.bin" "$OUT/frag.bin" "$PROGRAM"; do
    mcopy -i "$OUT/fat-chain.bin" "$f" ::
done
{
    for f in frag.bin fatchain.elf; do
        $FATIMG relocate "$OUT/fat-chain.bin" "$f" 1 > /dev/null
        $FATIMG relocate "$OUT/fat-chain.bin" "$f" 2 > /dev/null
    done
    for f in chain.bin frag.bin fatchain.elf; do
        $FATIMG entry "$OUT/fat-chain.bin" "$f" | sed -n "s/^chain=/$f /p"
        mcopy -n -i "$OUT/fat-chain.bin" "::$f" "$OUT/readback-$f"
    done
} > "$OUT/chains.txt" 2>&1 || true
sed 's/^/  /' "$OUT/chains.txt"
{
    cmp -s "$OUT/readback-chain.bin" "$OUT/chain.bin" && cmp -s "$OUT/readback-frag.bin" "$OUT/frag.bin" &&
        cmp -s "$OUT/readback-fatchain.elf" "$PROGRAM" && echo "mtools reads every file back unchanged"
    # A fragmented chain has a link that goes backwards.
    for f in frag.bin fatchain.elf; do
        awk -v f="$f" '$1 == f { n = split($2, c, ","); for (i = 2; i <= n; i++) if (c[i] + 0 < c[i - 1] + 0) back = 1;
            if (back && n >= 4) print f " is fragmented" }' "$OUT/chains.txt"
    done
    # The pattern words of fatchain.elf reach past its second cluster.
    python3 - "$PROGRAM" "$cluster_bytes" <<'EOF'
import struct, sys
data, cluster = open(sys.argv[1], 'rb').read(), int(sys.argv[2])
shoff, shentsize, shnum, shstrndx = struct.unpack_from('<I', data, 32)[0], *struct.unpack_from('<HHH', data, 46)
sections = [struct.unpack_from('<IIIIII', data, shoff + i * shentsize) for i in range(shnum)]
strtab = sections[shstrndx][4]
for name, _type, _flags, _addr, offset, size in sections:
    if data[strtab + name:data.index(b'\0', strtab + name)] == b'.rodata' and offset + size > 2 * cluster:
        print('fatchain.elf pattern data reaches cluster 3')
EOF
} > "$OUT/fixture.txt" 2>&1 || true
check "fixture: mtools reads every file back unchanged"  "$OUT/fixture.txt" "mtools reads every file back unchanged" line
check "fixture: frag.bin chain is fragmented"            "$OUT/fixture.txt" "frag.bin is fragmented" line
check "fixture: fatchain.elf chain is fragmented"        "$OUT/fixture.txt" "fatchain.elf is fragmented" line
check "fixture: fatchain.elf data reaches cluster 3"     "$OUT/fixture.txt" "fatchain.elf pattern data reaches cluster 3" line

echo "fat-chain: host check of multi-cluster reads"
host_check check -Wl,--wrap=diskstreamer_seek -- scripts/tests/host/fat-chain.c scripts/tests/host/fat-host.c "${HOST_BASE_FILES[@]}" \
    kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- "$OUT/fat-chain.bin" "CHAIN   BIN" "$OUT/chain.bin" "FRAG    BIN" "$OUT/frag.bin" \
    "FATCHAINELF" "$PROGRAM"
check "host check: every file read back through the FAT"  "$HOST_LOG"  "fat-chain host check: 0 of 3 files failed" line
# HOST_ONLY=1: stop after the host check (scripts/tests/fat-size.sh runs it that way at -Os).
if [ "${HOST_ONLY:-0}" != 0 ]; then
    host_end
    exit 0
fi

# QEMU: fatchain.elf reports its results on the debug log; blank.elf must start afterwards.
qemu_start "$OUT/fat-chain.bin" "$OUT"
fatchain_status=; blank_status=
: > "$OUT/fatchain.log"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "fatchain.elf" "$RUN_TIMEOUT" && fatchain_status=$Q_STATUS || true
    cp "$Q_RUN_LOG" "$OUT/fatchain.log"
    wait_shell "$RUN_TIMEOUT" && run_program "blank.elf after" "$RUN_TIMEOUT" && blank_status=$Q_STATUS || true
fi
qemu_stop || true

check "no kernel panic (debug log)"                 "$Q_LOG"            "$Q_PANIC" absent
tap_check "fatchain.elf found every pattern word"   "$OUT/fatchain.log"
check_that "fatchain.elf exited with status 0"      test "$fatchain_status" = 0
check_that "blank.elf started afterwards (status 0)" test "$blank_status" = 0

check_image_unchanged
finish fat-chain
