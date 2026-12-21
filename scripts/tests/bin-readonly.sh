#!/usr/bin/env bash
#
# 0:/bin is read-only in the image the build makes: nothing can be added to it, renamed into it,
# renamed out of it or removed from it, and the directory itself can't be renamed or removed.
# Every such call returns -ERDONLY (syscalls 13 and 25 with WRITE or APPEND, also by a relative
# name after chdir, 22, 21, 20, 23); reading its programs, listing it and writing an existing
# writable file in it still work (programs/bintest, one TAP line per call, on the debug log).
#
# bin/os.bin is copied, so the read-only bit under test comes from the build, not from this
# script. The copy gets bintest.elf, W.TXT in the root and the writable W2.TXT and W3.TXT in
# 0:/bin (mcopy ignores the directory's bit). After the run mdir must list the same names as
# before, in 0:/bin and in the root, and fsck.fat -n must find nothing.
#
# Needs mtools, fsck.fat. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

PROGRAM=programs/bintest/build/bintest.elf
host_begin bin-readonly "$PROGRAM"
IMAGE="$OUT/bin.img"
cp bin/os.bin "$IMAGE"
mcopy -i "$IMAGE" "$PROGRAM" ::BINTEST.ELF
printf 'w\n' > "$OUT/w.txt"
mcopy -i "$IMAGE" "$OUT/w.txt" ::W.TXT
mcopy -i "$IMAGE" "$OUT/w.txt" ::bin/W2.TXT
mcopy -i "$IMAGE" "$OUT/w.txt" ::bin/W3.TXT

eval "$(python3 -B scripts/tests/lib/fatimg.py info "$IMAGE")"
total=$(od -An -tu2 -j19 -N2 "$IMAGE")
[ "$total" != 0 ] || total=$(od -An -tu4 -j32 -N4 "$IMAGE")
CLUSTERS=$(((total - data_sector) / sectors_per_cluster))
names() { mdir -b -s -i "$IMAGE" :: 2> /dev/null | LC_ALL=C sort; }
names > "$OUT/names-before.txt" || true
# mattrib prints the attribute letters before the name; R is read-only.
mattrib -i "$IMAGE" ::bin 2> /dev/null | awk '{ sub(/::.*/, "") } index($0, "R") { print "read-only" }' > "$OUT/attr-bin.txt" || true
check "the built image marks 0:/bin read-only" "$OUT/attr-bin.txt" "read-only" line

echo "bin-readonly: run bintest.elf"
qemu_start "$IMAGE" "$OUT"
status=none after=none
: > "$OUT/bintest.log"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "bintest.elf" "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-none}"
    cp "$Q_RUN_LOG" "$OUT/bintest.log"
    if wait_shell "$RUN_TIMEOUT" && run_program "blank.elf" "$RUN_TIMEOUT"; then after="$Q_STATUS"; fi
fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
tap_check "every call in 0:/bin gave what the contract says" "$OUT/bintest.log"
check_that "bintest.elf exited with status 0" test "$status" = 0
check_that "blank.elf runs afterwards (the shell still starts programs)" test "$after" = 0

echo "bin-readonly: the image, from outside"
names > "$OUT/names-after.txt" || true
check_that "mdir: the same names as before the run, in 0:/bin and in the root" cmp -s "$OUT/names-before.txt" "$OUT/names-after.txt"
diff "$OUT/names-before.txt" "$OUT/names-after.txt" | sed 's/^/  /' || true
fsck_clean "fsck.fat: clean after the calls" "$IMAGE" "$CLUSTERS" "$OUT/fsck-final.log"

check_image_unchanged
finish bin-readonly
