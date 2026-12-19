#!/usr/bin/env bash
#
# Paths relative to the current directory, rooted at "/", with ".." and with a trailing "/" in the
# path syscalls: 13 and 25 (open), 20 (unlink), 21 (rename), 22 (mkdir), 23 (rmdir), 24 (readdir).
# The resolver itself is checked on the host by path-resolve.sh; this runs the real kernel.
#
# bin/os.bin is copied and given reltest.elf (programs/reltest) and a tree made with mtools under
# TREE: files to read, remove and rename (with and without an extension, with a long name), a
# directory SUB, a directory named like a file (DIR.TXT) and files with no extension. The shell runs
# "reltest.elf": it changes into TREE and calls each of the seven syscalls with a relative, a rooted,
# a ".." and a trailing-"/" path (and the absolute path as a control). A trailing "/" (or "/.") names a
# directory or nothing: a file gives -ENOTDIR, a missing name -ENOENT and is never created, and a
# file in the middle of a path gives -ENOTDIR; so does rmdir or readdir of a file. The results are TAP lines on the debug log
# (programs/stdlib/src/tap.h). Afterwards the image is read from outside: mdir lists exactly the
# entries that should exist (directories marked), mtype shows the bytes written through the new paths,
# and fsck.fat -n finds nothing. Before the relative paths every one of these calls gave -EINVARG and
# the first result line is "not ok".
#
# Needs mtools, fsck.fat. Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/fsck-fat.sh

PROGRAM=programs/reltest/build/reltest.elf
host_begin file-relative "$PROGRAM"
IMAGE="$OUT/relative.img"
cp bin/os.bin "$IMAGE"

echo "file-relative: fixture"
mcopy -i "$IMAGE" "$PROGRAM" ::RELTEST.ELF
mmd -i "$IMAGE" ::TREE ::TREE/SUB ::TREE/DIR.TXT ::TREE/RD1 ::TREE/RD2 ::TREE/RD3 ::TREE/RD4 ::TREE/RD5.TXT ::TREE/MV ::TREE/MVB
put() { printf '%s\n' "$1" > "$OUT/content.txt"; mcopy -i "$IMAGE" "$OUT/content.txt" "::TREE/$2"; }
put alpha A.TXT
put noext NOEXT
put long "Long name file.txt"
put inner SUB/IN.TXT
put inner2 SUB/IN2.TXT
put d DIR.TXT/D.TXT
for f in DEL1.TXT DEL2.TXT DEL3.TXT DEL4.TXT DELNE "Del long.txt" R1.TXT R2.TXT R3.TXT RNE; do put x "$f"; done
sort_lines() { LC_ALL=C sort; }

eval "$(python3 -B scripts/tests/lib/fatimg.py info "$IMAGE")"
total=$(od -An -tu2 -j19 -N2 "$IMAGE")
[ "$total" != 0 ] || total=$(od -An -tu4 -j32 -N4 "$IMAGE")
CLUSTERS=$(((total - data_sector) / sectors_per_cluster))
fsck_clean "fsck.fat: the fixture is clean" "$IMAGE" "$CLUSTERS" "$OUT/fsck-fixture.log"

echo "file-relative: run reltest.elf"
qemu_start "$IMAGE" "$OUT"
status=none after=none
: > "$OUT/reltest.log"
if wait_shell "$BOOT_TIMEOUT"; then
    run_program "reltest.elf" "$RUN_TIMEOUT" || true
    status="${Q_STATUS:-none}"
    cp "$Q_RUN_LOG" "$OUT/reltest.log"
    if wait_shell "$RUN_TIMEOUT" && run_program "blank.elf" "$RUN_TIMEOUT"; then after="$Q_STATUS"; fi
fi
qemu_stop || true

check "no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
tap_check "every path call gave what the contract says" "$OUT/reltest.log"
check_that "reltest.elf exited with status 0" test "$status" = 0
check_that "blank.elf runs afterwards (the shell still starts programs)" test "$after" = 0

echo "file-relative: the image, from outside"
cat > "$OUT/expect.txt" << 'EOF'
::/TREE/A.TXT
::/TREE/Created long c.txt
::/TREE/Created long.txt
::/TREE/DIR.TXT/
::/TREE/DIR.TXT/D.TXT
::/TREE/IN2UP.TXT
::/TREE/Long dir name/
::/TREE/Long name file.txt
::/TREE/M1/
::/TREE/M2/
::/TREE/M3/
::/TREE/M4/
::/TREE/M5.TXT/
::/TREE/MV2/
::/TREE/MVC/
::/TREE/NEW13.TXT
::/TREE/NEW13C.TXT
::/TREE/NOEXT
::/TREE/R1B.TXT
::/TREE/R2B.TXT
::/TREE/RNE2
::/TREE/SUB/
::/TREE/SUB/Created long b.txt
::/TREE/SUB/IN.TXT
::/TREE/SUB/NEW13B.TXT
::/TREE/SUB/R3B.TXT
EOF
mdir -b -s -i "$IMAGE" ::TREE 2> /dev/null | sort_lines > "$OUT/after.txt" || true
check_that "mdir: exactly the expected entries, directories marked, nothing created for a name with a slash" cmp -s "$OUT/after.txt" "$OUT/expect.txt"
diff "$OUT/expect.txt" "$OUT/after.txt" | sed 's/^/  /' || true
content() { mtype -i "$IMAGE" "::TREE/$1" 2> /dev/null | tr -d '\r' || true; }
check_that "mtype: the files made through relative, rooted and .. paths hold their bytes" test \
    "$(content NEW13.TXT)|$(content SUB/NEW13B.TXT)|$(content NEW13C.TXT)|$(content 'Created long.txt')|$(content 'SUB/Created long b.txt')|$(content 'Created long c.txt')" = \
    "n13|n13b|n13c|c25|c25b|c25c"
check_that "mtype: the files that were moved kept their bytes" test \
    "$(content SUB/R3B.TXT)|$(content IN2UP.TXT)|$(content R1B.TXT)|$(content RNE2)" = "x|inner2|x|x"
check_that "mtype: the refused calls left A.TXT, NOEXT and DIR.TXT/D.TXT alone" test \
    "$(content A.TXT)|$(content NOEXT)|$(content DIR.TXT/D.TXT)" = "alpha|noext|d"
fsck_clean "fsck.fat: clean after the calls" "$IMAGE" "$CLUSTERS" "$OUT/fsck-final.log"

check_image_unchanged
finish file-relative
