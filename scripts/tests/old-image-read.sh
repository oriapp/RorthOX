#!/usr/bin/env bash
#
# The kernel of this build still reads a disk made with an old layout, whatever layout bin/os.bin
# has. This must pass before and after a change of the default layout. Two images:
#   history   64 KiB clusters, 64 root entries, a BPB of 7,812,500 sectors on a 16 MiB data area
#             (scripts/tests/lib/legacy-fat-image.py history: the image the first Makefile made,
#             without a root label entry)
#   batch7    the layout bin/os.bin had before the boot area grew: 256 reserved sectors, 2 KiB
#             clusters, 512 root entries, 32-sector FATs (legacy-fat-image.py batch7); fsck.fat -n
#             finds nothing on it, before and after
#
# Each image gets FILETEST.ELF and, made on the host, what "filetest.elf write" leaves behind:
# DATA.BIN (70,000 pattern bytes and "tail\n", read-only; its first clusters are a hole left by a
# deleted file and the last ones come after GAP.BIN, 64 KiB of 0xDB bytes, so reading the clusters
# in disk order instead of the chain gives wrong bytes), OLDFILE.TXT, CHILD.TXT and SUB/NOTE.TXT.
# The kernel of this build starts through QEMU's Multiboot loader with that image as drive 0 and
# loads the shell from it; "filetest.elf oldread" then reads every file through the 8.3 file
# syscalls (open, read, seek, stat, close) and compares each byte with what was written; a WRITE
# open of DATA.BIN must give -ERDONLY. The program reports on the debug log (TAP lines,
# programs/stdlib/src/tap.h) and exits with status 0. The image must not change. bin/os.bin must
# not change.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh
# The legacy image is only the disk (legacy-fat-image.py says why): start bin/kernel.bin through Multiboot.
Q_KERNEL=bin/kernel.bin

OUT=${RORTHOX_TEST_ROOT:-build/tests}/old-image-read
PROGRAM=programs/filetest/build/filetest.elf
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
LEGACY="python3 -B scripts/tests/lib/legacy-fat-image.py"
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] || { echo "old-image-read: run 'make all' first" >&2; exit 1; }
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
rm -rf "$OUT"
mkdir -p "$OUT"

python3 -c 'import sys
open(sys.argv[1], "wb").write(bytes(((i * 7 + i // 251) & 0xFF) for i in range(70000)) + b"tail\n")' "$OUT/data.bin"
printf 'new\n' > "$OUT/oldfile.txt"
printf 'child\n' > "$OUT/child.txt"
printf 'note\n' > "$OUT/note.txt"
head -c 65536 /dev/zero > "$OUT/hole.bin"
head -c 65536 /dev/zero | tr '\0' '\333' > "$OUT/gap.bin"

# populate <image>: the files of the header comment, made the way the old kernel left them.
populate() {
    mcopy -i "$1" "$PROGRAM" ::FILETEST.ELF
    mcopy -i "$1" "$OUT/hole.bin" ::HOLE.BIN
    mcopy -i "$1" "$OUT/gap.bin" ::GAP.BIN
    mdel -i "$1" ::HOLE.BIN
    mcopy -i "$1" "$OUT/data.bin" ::DATA.BIN
    mcopy -i "$1" "$OUT/oldfile.txt" ::OLDFILE.TXT
    mcopy -i "$1" "$OUT/child.txt" ::CHILD.TXT
    mmd -i "$1" ::SUB
    mcopy -i "$1" "$OUT/note.txt" ::SUB/NOTE.TXT
    mattrib -i "$1" +r ::DATA.BIN
}

# fixture <tag> <image> <fixture.txt>: facts about the image made, one per line. DATA.BIN's chain
# must jump over GAP.BIN's first cluster ("fragmented").
fixture() {
    local tag="$1" img="$2" txt="$3" chain gap
    {
        $FATIMG info "$img" | grep -E '^(cluster_bytes|root_entries)='
        $FATIMG entry "$img" DATA.BIN | grep '^chain='
        $FATIMG entry "$img" GAP.BIN | sed -n 's/^chain=/gap=/p'
        mtype -i "$img" ::DATA.BIN | cmp -s - "$OUT/data.bin" && echo "DATA.BIN reads back on the host"
    } > "$txt" 2>&1 || true
    chain=$(sed -n 's/^chain=//p' "$txt")
    gap=$(sed -n 's/^gap=//p' "$txt" | cut -d, -f1)
    echo "  $tag: DATA.BIN chain: $chain, GAP.BIN starts at $gap"
    awk -F, -v gap="$gap" '{ for (i = 1; i < NF; i++) if (gap == $i + 1 && $(i + 1) > gap) { print "fragmented"; exit } }' <<< "$chain" >> "$txt"
    check "$tag fixture: DATA.BIN's clusters on both sides of GAP.BIN" "$txt" "fragmented" line
    check "$tag fixture: DATA.BIN reads back on the host"  "$txt" "DATA.BIN reads back on the host" line
}

# read_back <tag> <image>: boot <image>, run "filetest.elf oldread", then blank.elf; the image must not change.
read_back() {
    local tag="$1" img="$2" d="$OUT/$1" before
    before=$(sha256sum "$img" | cut -d' ' -f1)
    echo "old-image-read: $tag, boot from the old-layout image"
    qemu_start "$img" "$d/boot"
    if wait_shell "$BOOT_TIMEOUT"; then
        echo up > "$d/shell.txt"
        run_program "filetest.elf oldread" "$RUN_TIMEOUT" || true
        echo "status=$Q_STATUS" > "$d/status.txt"
        cp "$Q_RUN_LOG" "$d/oldread.log"
        local after=none
        if wait_shell "$RUN_TIMEOUT" && run_program "blank.elf after" "$RUN_TIMEOUT"; then after=$Q_STATUS; fi
        echo "status=$after" > "$d/after.status"
    fi
    qemu_stop || true
    check "$tag: the shell loaded from the old image and came up" "$d/shell.txt" "up" line
    tap_check "$tag: every file read back byte for byte"    "$d/oldread.log"
    check "$tag: filetest oldread exited with status 0"     "$d/status.txt" "status=0" line
    check "$tag: blank.elf runs afterwards from the old image"  "$d/after.status" "status=0" line
    check "$tag: no kernel panic"                           "$d/boot/debugcon.log" "$Q_PANIC" absent
    [ "$(sha256sum "$img" | cut -d' ' -f1)" = "$before" ] && echo unchanged > "$d/old-image.txt" || echo changed > "$d/old-image.txt"
    check "$tag: the old image not changed by the reads"    "$d/old-image.txt" "unchanged" line
}

mkdir -p "$OUT/history" "$OUT/batch7"

IMG="$OUT/history/old-image.bin"
$LEGACY history "$IMG" > "$OUT/history/legacy.txt"
populate "$IMG"
fixture history "$IMG" "$OUT/history/fixture.txt"
{
    $FATIMG info "$IMG" | grep -E '^(cluster_bytes|root_entries)='
    $LEGACY check "$IMG" > /dev/null && echo "legacy BPB and length"
} > "$OUT/history/geometry.txt" 2>&1 || true
check "history fixture: 64 KiB clusters"                  "$OUT/history/geometry.txt" "cluster_bytes=65536" line
check "history fixture: 64 root entries"                  "$OUT/history/geometry.txt" "root_entries=64" line
check "history fixture: still the legacy BPB and length"  "$OUT/history/geometry.txt" "legacy BPB and length" line
read_back history "$IMG"

IMG7="$OUT/batch7/old-image.bin"
$LEGACY batch7 "$IMG7" > "$OUT/batch7/legacy.txt"
populate "$IMG7"
fixture batch7 "$IMG7" "$OUT/batch7/fixture.txt"
{
    $FATIMG info "$IMG7" | grep -E '^(reserved|cluster_bytes|root_entries)='
} > "$OUT/batch7/geometry.txt" 2>&1 || true
check "batch7 fixture: 256 reserved sectors"               "$OUT/batch7/geometry.txt" "reserved=256" line
check "batch7 fixture: 2 KiB clusters"                     "$OUT/batch7/geometry.txt" "cluster_bytes=2048" line
check "batch7 fixture: 512 root entries"                   "$OUT/batch7/geometry.txt" "root_entries=512" line
clusters=$(sed -n 's/^clusters=//p' "$OUT/batch7/legacy.txt")
fsck_clean "batch7 fixture: fsck.fat finds nothing" "$IMG7" "$clusters" "$OUT/batch7/fsck-before.txt"
read_back batch7 "$IMG7"
fsck_clean "batch7: fsck.fat finds nothing after the reads" "$IMG7" "$clusters" "$OUT/batch7/fsck-after.txt"

[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"        "$OUT/image.txt" "unchanged" line
finish old-image-read
