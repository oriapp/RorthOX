#!/usr/bin/env bash
#
# Syscall 22, rorthox_mkdir(path): create one empty directory with a short or ASCII long name in an
# existing directory (never missing parents). A name that exists (as a file or a directory, by its
# long name or its alias, in any letter case) or whose alias is the volume label's is -EEXIST, a
# missing parent -ENOENT, a file used as a parent -ENOTDIR, a read-only parent -ERDONLY, the root
# (it exists) -EEXIST (also the root), a bad name -EINVARG, no room -ENOSPC.
#
# scripts/tests/lib/mkdir-image.py makes the image with mtools (bin/os.bin plus fstest.elf; KEEP.TXT,
# d with a file in it, a read-only directory, `full` with every slot of its one cluster used, the
# volume label RORTHOX, root fillers so that a long name's records cross a root sector, and every
# free cluster filled with 0xA5 so a directory cluster that isn't zeroed shows). Everything the guest
# must have done is checked from outside with mtools and raw reads (70 directories: attribute 0x10,
# size 0, a chain ended in both FATs, "." and ".." right, the rest of the cluster zero; the parent
# grown when it was full; a file made through 25 inside a new directory; refused names absent; the
# rest of the volume as it was) and the final image with a strict fsck.fat.
#
# Host check (scripts/tests/host/file-mkdir.c, AddressSanitizer + UndefinedBehaviorSanitizer):
# the real handler (kernel/isr80h/fs.c), handle table (kernel/task/process.c), VFS, fat16.c and
# vfat.c on the image disk model. Only the copy of the path (which must ask for exactly
# 260 bytes) is a stand-in. The order of refusals (path copy, then the path
# syntax, then the file system) with no disk access, every refusal writing nothing and leaking
# nothing, -ENOSPC with no room for the child or for the parent's growth, every allocation, write
# and flush failing in turn; the order of the writes (child cluster, its FAT entry in both FATs, the
# parent's growth, long-name records, the short record last, each flushed) with every crash state of
# every cut checked against "a published name is a directory with a zeroed cluster ended in both
# FATs"; the exported image checked with mkdir-image.py and fsck.fat. A last case on a 512-byte-cluster
# volume (small.img): a 254-character name (21 slots) in a parent with 2 free slots needs two growth
# clusters, and the child directory must be the next free cluster after them, not the second one.
#
# QEMU: the shell runs fstest.elf mkdir, which makes the same calls through the real ABI and the
# real checked copies (fstest.elf is the same program for every kernel: on a kernel without
# syscall 22 its first call returns 0 and it reports "not ok 1 mkdir # long name listed"
# (the results are TAP lines on the debug log, programs/stdlib/src/tap.h).
#
# Needs python3, mtools, fsck.fat. Env: HOST_CC=cc   HOST_OPT=-O0 (the host check's optimization)
# BOOT_TIMEOUT=60   RUN_TIMEOUT=120   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh
. ./scripts/tests/lib/fstest.sh

PROGRAM=programs/fstest/build/fstest.elf
host_begin file-mkdir "$PROGRAM"
FIX="$OUT/fixtures"
Q="$OUT/qemu"
rm -rf "$FIX" "$Q"

echo "file-mkdir: fixtures"
if python3 -B scripts/tests/lib/mkdir-image.py make "$FIX" bin/os.bin "$PROGRAM" > "$OUT/fixtures.log" 2>&1; then
    echo built > "$OUT/fixtures.txt"
else
    sed 's/^/  /' "$OUT/fixtures.log"
fi
check "fixtures built by mtools" "$OUT/fixtures.txt" "built" line
read -r image clusters < "$FIX/counts.txt" 2> /dev/null || { image=mkdir.img; clusters=0; }
read -r small_image small_clusters < <(sed -n 2p "$FIX/counts.txt" 2> /dev/null) || true
[ -n "${small_image:-}" ] || { small_image=small.img; small_clusters=0; }
fsck_clean "fsck.fat: the fixture image is clean" "$FIX/$image" "$clusters" "$OUT/fsck-fixture.log"
fsck_clean "fsck.fat: the 512-byte-cluster fixture image is clean" "$FIX/$small_image" "$small_clusters" "$OUT/fsck-small.log"

echo "file-mkdir: host check"
host_check check -ffunction-sections -fdata-sections $HOST_UBSAN -- \
    scripts/tests/host/file-mkdir.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/isr80h/fs.c kernel/task/process.c kernel/fs/path.c kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -Wl,--gc-sections -- \
    "$FIX/before.img" "$OUT/host-export.img" "$FIX/$small_image" "$OUT/host-export-small.img"
grep -E "^mkdir host check: [1-9][0-9]* checks, 0 failed$" "$HOST_LOG" > "$OUT/host-summary.txt" 2> /dev/null || true
check "host check: every check passed" "$OUT/host-summary.txt" "checks, 0 failed"
fsck_clean "fsck.fat: the image the host check exported is clean" "$OUT/host-export.img" "$clusters" "$OUT/fsck-host.log"
fsck_clean "fsck.fat: the 512-byte-cluster image the host check exported is clean" "$OUT/host-export-small.img" "$small_clusters" "$OUT/fsck-host-small.log"
if python3 -B scripts/tests/lib/mkdir-image.py export "$OUT/host-export.img" "$FIX/before.img" > "$OUT/host-inspect.log" 2>&1; then
    echo done > "$OUT/host-inspect.txt"
else
    echo failed > "$OUT/host-inspect.txt"
fi
check "mtools and raw reads: the host check made its directories right" "$OUT/host-inspect.txt" "done" line
check "host export inspection: no FAIL line" "$OUT/host-inspect.log" "FAIL " absent
echo "  host export: $(grep -c "^ok" "$OUT/host-inspect.log" || true) inspection checks ok"
grep "^FAIL" "$OUT/host-inspect.log" | head -n 20 | sed "s/^/  /" || true

echo "file-mkdir: QEMU"
mkdir -p "$Q"
cp "$FIX/$image" "$Q/mkdir.img"
cp "$FIX/before.img" "$Q/before.img"
fstest_run "$Q/mkdir.img" "$Q" mkdir

echo "file-mkdir: the image, from outside"
if python3 -B scripts/tests/lib/mkdir-image.py inspect "$Q" > "$Q/inspect.log" 2>&1; then
    echo done > "$Q/inspect.txt"
else
    echo failed > "$Q/inspect.txt"
fi
echo "  $(grep -c "^ok" "$Q/inspect.log" || true) inspection checks ok"
grep "^FAIL" "$Q/inspect.log" | head -n 20 | sed "s/^/  /" || true
check "mtools and raw reads: made, refused, unchanged and allocated as expected" "$Q/inspect.txt" "done" line
check "inspection: no FAIL line" "$Q/inspect.log" "FAIL " absent
fsck_clean "fsck.fat: the image the guest left is clean" "$Q/mkdir.img" "$clusters" "$OUT/fsck-final.log"

check_image_unchanged
finish file-mkdir
