#!/usr/bin/env bash
#
# The kernel of this build still reads a disk made with the old layout: 64 KiB clusters, 64 root
# entries, a BPB of 7,812,500 sectors on a 16 MiB data area (scripts/tests/lib/legacy-fat-image.py
# history: the image the old Makefile made, without a root label entry), whatever layout bin/os.bin
# has. This must pass before and after a change of the default layout.
#
# The image gets FILETEST.ELF and, made on the host, what "filetest.elf write" leaves behind:
# DATA.BIN (70,000 pattern bytes and "tail\n", two clusters, read-only; its first cluster is a
# hole left by a deleted file and its second comes after GAP.BIN, a cluster of 0xDB bytes, so
# reading the clusters in disk order instead of the chain gives wrong bytes), OLDFILE.TXT,
# CHILD.TXT and SUB/NOTE.TXT. The kernel of this build starts through QEMU's Multiboot loader with
# that image as drive 0 and loads the shell from it; "filetest.elf oldread" then reads every file
# through the 8.3 file syscalls (open, read, seek, stat, close) and compares each byte with what was
# written; a WRITE open of DATA.BIN must give -ERDONLY. The program reports on the debug log (TAP
# lines, programs/stdlib/src/tap.h) and exits with status 0. The image must not change. bin/os.bin
# must not change.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
# The legacy image is only the disk (legacy-fat-image.py says why): start bin/kernel.bin through Multiboot.
Q_KERNEL=bin/kernel.bin

OUT=${RORTHOX_TEST_ROOT:-build/tests}/old-image-read
PROGRAM=programs/filetest/build/filetest.elf
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "old-image-read: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$OUT"
mkdir -p "$OUT"

IMG="$OUT/old-image.bin"
python3 -B scripts/tests/lib/legacy-fat-image.py history "$IMG" > "$OUT/legacy.txt"
python3 -c 'import sys
open(sys.argv[1], "wb").write(bytes(((i * 7 + i // 251) & 0xFF) for i in range(70000)) + b"tail\n")' "$OUT/data.bin"
printf 'new\n' > "$OUT/oldfile.txt"
printf 'child\n' > "$OUT/child.txt"
printf 'note\n' > "$OUT/note.txt"
head -c 65536 /dev/zero > "$OUT/hole.bin"
head -c 65536 /dev/zero | tr '\0' '\333' > "$OUT/gap.bin"
mcopy -i "$IMG" "$PROGRAM" ::FILETEST.ELF
mcopy -i "$IMG" "$OUT/hole.bin" ::HOLE.BIN
mcopy -i "$IMG" "$OUT/gap.bin" ::GAP.BIN
mdel -i "$IMG" ::HOLE.BIN
mcopy -i "$IMG" "$OUT/data.bin" ::DATA.BIN
mcopy -i "$IMG" "$OUT/oldfile.txt" ::OLDFILE.TXT
mcopy -i "$IMG" "$OUT/child.txt" ::CHILD.TXT
mmd -i "$IMG" ::SUB
mcopy -i "$IMG" "$OUT/note.txt" ::SUB/NOTE.TXT
mattrib -i "$IMG" +r ::DATA.BIN
{
    $FATIMG info "$IMG" | grep -E '^(cluster_bytes|root_entries)='
    $FATIMG entry "$IMG" DATA.BIN | grep '^chain='
    $FATIMG entry "$IMG" GAP.BIN | sed -n 's/^chain=/gap=/p'
    python3 -B scripts/tests/lib/legacy-fat-image.py check "$IMG" > /dev/null && echo "legacy BPB and length"
    mtype -i "$IMG" ::DATA.BIN | cmp -s - "$OUT/data.bin" && echo "DATA.BIN reads back on the host"
} > "$OUT/fixture.txt" 2>&1 || true
chain=$(sed -n 's/^chain=//p' "$OUT/fixture.txt")
gap=$(sed -n 's/^gap=//p' "$OUT/fixture.txt")
echo "  DATA.BIN chain: $chain, GAP.BIN: $gap"
awk -F, -v gap="$gap" 'NF == 2 && gap == $1 + 1 && $2 > gap { print "fragmented" }' <<< "$chain" >> "$OUT/fixture.txt"
check "fixture: 64 KiB clusters"                  "$OUT/fixture.txt" "cluster_bytes=65536" line
check "fixture: 64 root entries"                  "$OUT/fixture.txt" "root_entries=64" line
check "fixture: still the legacy BPB and length"  "$OUT/fixture.txt" "legacy BPB and length" line
check "fixture: DATA.BIN's 2 clusters on both sides of GAP.BIN" "$OUT/fixture.txt" "fragmented" line
check "fixture: DATA.BIN reads back on the host"  "$OUT/fixture.txt" "DATA.BIN reads back on the host" line
image_before=$(sha256sum "$IMG" | cut -d' ' -f1)

echo "old-image-read: boot from the old-layout image"
qemu_start "$IMG" "$OUT/boot"
if wait_shell "$BOOT_TIMEOUT"; then
    echo up > "$OUT/shell.txt"
    run_program "filetest.elf oldread" "$RUN_TIMEOUT" || true
    echo "status=$Q_STATUS" > "$OUT/status.txt"
    cp "$Q_RUN_LOG" "$OUT/oldread.log"
    after=none
    if wait_shell "$RUN_TIMEOUT" && run_program "blank.elf after" "$RUN_TIMEOUT"; then after=$Q_STATUS; fi
    echo "status=$after" > "$OUT/after.status"
fi
qemu_stop || true

check "the shell loaded from the old image and came up" "$OUT/shell.txt" "up" line
tap_check "every file read back byte for byte"    "$OUT/oldread.log"
check "filetest oldread exited with status 0"     "$OUT/status.txt" "status=0" line
check "blank.elf runs afterwards from the old image"  "$OUT/after.status" "status=0" line
check "no kernel panic"                           "$OUT/boot/debugcon.log" "$Q_PANIC" absent
[ "$(sha256sum "$IMG" | cut -d' ' -f1)" = "$image_before" ] && echo unchanged > "$OUT/old-image.txt" || echo changed > "$OUT/old-image.txt"
check "the old image not changed by the reads"    "$OUT/old-image.txt" "unchanged" line
[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"        "$OUT/image.txt" "unchanged" line
finish old-image-read
