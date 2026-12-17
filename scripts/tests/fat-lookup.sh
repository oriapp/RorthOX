#!/usr/bin/env bash
#
# FAT16 lookup: an entry after a deleted slot must be found (the directory size counts raw slots
# and lookup skips deleted ones), the root directory scan must stay inside the root, the first of
# two equal names wins without leaking the other, only the low first-cluster word counts on FAT16,
# and fseek() can reach the end of a file but not go past it. A name that is nowhere is reported as
# not found (-ENOENT), and nothing else is.
#
# Three copies of the legacy layout (scripts/tests/lib/legacy-fat-image.py history: 64 root
# entries, no label entry), whatever layout bin/os.bin has, built with mtools and
# scripts/tests/lib/fatimg.py:
#   deleted  zap.elf and later.elf (both blank.elf) in the root and in directory ldir; zap.elf is
#            deleted afterwards, so a deleted slot lies right before later.elf in both.
#   full     every root slot used by short entries (zero-size fillers), last.bin in the last one,
#            no 0x00 end slot.
#   odd      dup1.bin and dup2.bin with dup2.bin's entry renamed to DUP1.BIN, hiword.bin with its
#            high first-cluster word set to 0x4000 (a reserved field on FAT16), seek.bin, empty.bin.
#
# Host check (scripts/tests/host/fat-lookup.c): the real file.c, pparser.c, fat16.c and streamer.c
# open and read these files and seek in seek.bin and empty.bin; see that file for the cases.
# QEMU (deleted image): the shell starts later.elf and ldir/later.elf, then later.elf once more; each
# ends (the "# end <path>" line on the debug log names the file that ran) with status 0, so the shell
# gets the keys back. bin/os.bin must not change.
#
# Needs python3. Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=60
#      HOST_OPT=-O0 (the host check's optimization)   HOST_ONLY=1 (stop after the host check)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh
# The legacy image is only the disk (legacy-fat-image.py says why): start bin/kernel.bin through Multiboot.
Q_KERNEL=bin/kernel.bin

BLANK_ELF=programs/blank/build/blank.elf
FATIMG="python3 -B scripts/tests/lib/fatimg.py"
host_begin fat-lookup "$BLANK_ELF"
rm -rf "$OUT/fill"
rm -f "$OUT"/*.bin "$OUT"/*.img

LEGACY="$OUT/legacy.img"
python3 -B scripts/tests/lib/legacy-fat-image.py history "$LEGACY" > "$OUT/legacy.txt"
$FATIMG info "$LEGACY" > "$OUT/geometry.txt"
. "$OUT/geometry.txt"
python3 - "$OUT" <<'EOF'
import sys
out = sys.argv[1]
def pattern(size, seed):
    return bytes(((i * seed) ^ (i >> 7) ^ seed) & 0xFF for i in range(size))
for name, size, seed in (('last.bin', 300, 71), ('dup1.bin', 1000, 73), ('dup2.bin', 2000, 79),
                         ('hiword.bin', 3000, 83), ('seek.bin', 5000, 89), ('empty.bin', 0, 1)):
    open('%s/%s' % (out, name), 'wb').write(pattern(size, seed))
EOF

# deleted: the directory first, so later.elf is the last entry in both places.
DELETED="$OUT/deleted.img"
cp "$LEGACY" "$DELETED"
mmd -i "$DELETED" ::ldir
mcopy -i "$DELETED" "$BLANK_ELF" ::ldir/zap.elf
mcopy -i "$DELETED" "$BLANK_ELF" ::ldir/later.elf
mcopy -i "$DELETED" "$BLANK_ELF" ::zap.elf
mcopy -i "$DELETED" "$BLANK_ELF" ::later.elf
mdel -i "$DELETED" ::zap.elf ::ldir/zap.elf

# full: zero-size fillers up to the last root slot, then last.bin.
FULL="$OUT/full.img"
cp "$LEGACY" "$FULL"
used=$($FATIMG slots "$FULL" | sed -n 's/^used_slots=//p')
mkdir -p "$OUT/fill"
for ((i = used; i < root_entries - 1; i++)); do : > "$OUT/fill/f$i.bin"; done
(cd "$OUT/fill" && mcopy -i "../full.img" $(ls -v) ::)
mcopy -i "$FULL" "$OUT/last.bin" ::

# odd: a duplicate name and a high cluster word.
ODD="$OUT/odd.img"
cp "$LEGACY" "$ODD"
for f in dup1.bin dup2.bin hiword.bin seek.bin empty.bin; do
    mcopy -i "$ODD" "$OUT/$f" ::
done
{
    $FATIMG slots "$DELETED" | sed 's/^/deleted root /'
    $FATIMG slots "$DELETED" ldir | sed 's/^/deleted ldir /'
    $FATIMG slots "$FULL" | sed 's/^/full root /'
    hiword_chain=$($FATIMG entry "$ODD" hiword.bin | sed -n 's/^chain=//p')
    $FATIMG rename "$ODD" dup2.bin dup1.bin > /dev/null
    $FATIMG set-high "$ODD" hiword.bin 0x4000 > /dev/null
    $FATIMG slots "$ODD" | sed 's/^/odd root /'
    mcopy -n -i "$DELETED" ::later.elf "$OUT/readback-later.elf"
    mcopy -n -i "$DELETED" ::ldir/later.elf "$OUT/readback-ldir-later.elf"
    mcopy -n -i "$FULL" ::last.bin "$OUT/readback-last.bin"
    cmp -s "$OUT/readback-later.elf" "$BLANK_ELF" && cmp -s "$OUT/readback-ldir-later.elf" "$BLANK_ELF" &&
        echo "later.elf and ldir/later.elf read back unchanged"
    cmp -s "$OUT/readback-last.bin" "$OUT/last.bin" && echo "last.bin reads back unchanged"
    echo "hiword chain=$hiword_chain"
} > "$OUT/fixture.txt" 2>&1 || true
# A deleted slot right before later.elf, which is the last entry, in the root and in ldir.
awk '/^deleted (root|ldir) slot=/ { split($3, s, "="); kind[$2, s[2]] = $4; name[$2, s[2]] = $5 }
     /^deleted (root|ldir) end=/ { split($3, e, "="); end[$2] = e[2] }
     END { for (d in end) { n = end[d]; if (n != "none" && name[d, n - 1] == "LATER___ELF" && kind[d, n - 2] == "deleted")
                                print "deleted slot before later.elf in " d } }' "$OUT/fixture.txt" > "$OUT/deleted.txt"
check "fixture: deleted slot right before later.elf in the root" "$OUT/deleted.txt" "deleted slot before later.elf in root" line
check "fixture: deleted slot right before later.elf in ldir"     "$OUT/deleted.txt" "deleted slot before later.elf in ldir" line
check "fixture: every root slot of the full image is used"       "$OUT/fixture.txt" "full root used_slots=$root_entries" line
check "fixture: the full root has no end slot"                   "$OUT/fixture.txt" "full root end=none" line
check "fixture: last.bin is in the last root slot"               "$OUT/fixture.txt" "full root slot=$((root_entries - 1)) used LAST____BIN" line
check "fixture: no long-name slots"                              "$OUT/fixture.txt" " lfn " absent
check "fixture: no volume label slots"                          "$OUT/fixture.txt" " label " absent
check "fixture: two root entries named DUP1.BIN"                 "$OUT/fixture.txt" "odd root slot=3 used DUP1____BIN" line
check "fixture: the second one too"                              "$OUT/fixture.txt" "odd root slot=2 used DUP1____BIN" line
check "fixture: later.elf files read back unchanged"             "$OUT/fixture.txt" "later.elf and ldir/later.elf read back unchanged" line
check "fixture: last.bin reads back unchanged"                   "$OUT/fixture.txt" "last.bin reads back unchanged" line

echo "fat-lookup: host check of lookup and seek"
host_check check -rdynamic -Wl,--wrap=diskstreamer_seek -- scripts/tests/host/fat-lookup.c scripts/tests/host/fat-host.c \
    "${HOST_BASE_FILES[@]}" kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- "$DELETED" "$FULL" "$ODD" "$BLANK_ELF" "$OUT/last.bin" \
    "$OUT/dup1.bin" "$OUT/hiword.bin" "$OUT/seek.bin"
check "host check: every lookup and seek case passed" "$HOST_LOG" "fat-lookup host check: 0 of 10 cases failed" line
# HOST_ONLY=1: stop after the host check (scripts/tests/fat-size.sh runs it that way at -Os).
if [ "${HOST_ONLY:-0}" != 0 ]; then
    host_end
    exit 0
fi

# QEMU, the deleted image: the shell starts later.elf (in the root) and ldir/later.elf, each behind a deleted slot,
# and later.elf once more. The run's "# end <path>" line says which file ran.
qemu_start "$DELETED" "$OUT"
if wait_shell "$BOOT_TIMEOUT"; then
    for step in "later.elf root" "ldir/later.elf sub" "later.elf again"; do
        wait_shell "$RUN_TIMEOUT" && run_program "$step" "$RUN_TIMEOUT" || break
        echo "status=$Q_STATUS" > "$OUT/status-${step##* }.txt"
        grep '^# end ' "$Q_RUN_LOG" >> "$OUT/ends.txt" || true
    done
fi
qemu_stop || true
for t in root sub again; do [ -f "$OUT/status-$t.txt" ] || echo "status=none" > "$OUT/status-$t.txt"; done
: >> "$OUT/ends.txt"

check "no kernel panic (debug log)"                 "$Q_LOG"               "$Q_PANIC" absent
check "later.elf after a deleted root slot started" "$OUT/status-root.txt"  "status=0" line
check "ldir/later.elf after a deleted slot started" "$OUT/status-sub.txt"   "status=0" line
check "later.elf again after both (the shell works)" "$OUT/status-again.txt" "status=0" line
check_that "the files that ended are the root's later.elf, ldir's, and the root's again" \
    test "$(sed 's/^# end //; s/^0://; s#^/##' "$OUT/ends.txt" | tr '\n' ' ')" = "later.elf ldir/later.elf later.elf "

check_image_unchanged
finish fat-lookup
