#!/usr/bin/env bash
#
# File syscalls 13-18 from ring 3, checked from outside with mtools and fsck.fat and by booting
# the written image again.
#
# The test image is the legacy layout with a root label (scripts/tests/lib/legacy-fat-image.py
# labelled: 64 KiB clusters, 64 root entries, the kernel of this build), whatever layout
# bin/os.bin has. It gets programs/filetest (FILETEST.ELF), KEEP.TXT, OLDFILE.TXT, a read-only
# RO.TXT, a directory SUB, 49 nested directories A/A/.../A holding TT.TXT (so "0:/A/.../TT.TXT"
# is 107 bytes: a longer path must not be cut down to it), and FILLER.BIN, which leaves 12 free
# clusters. The last usable cluster is worked out from the image size (QEMU's disk is the image
# rounded up to whole sectors) and the BPB, the way the kernel does it from IDENTIFY.
#
# Boot 1 runs filetest.elf write (create, >4 KiB in short writes, append after a seek, stat,
# seeks, read back, truncate, copy BLANK.ELF to COPY.ELF, create in SUB), then copy.elf from the
# shell (the loader finds and runs the new file), errors (bad handles, paths, pointers and stack
# operands, wrong modes, 17th open, mode -1 with every handle open, read-only file, directory), parent/child (a handle number is
# only valid in the process that opened it; the child leaves CHILD.TXT only if every one of its
# checks passed, the parent waits for it and reports; both programs end), nospace (until
# -ENOSPC), fullroot (until -ENOSPC), hold and crash (16 handles open at exit and at a #UD). Every
# mode reports on the debug log (TAP lines, programs/stdlib/src/tap.h) and ends with exit status 0;
# the shell starts the next one when the program's "# end" line is there. The kernel's global
# descriptor table (file_descriptors, from build/kernel.map) is read with the QEMU monitor, the
# only way to see it: 16 entries while a program holds its handles, none after it ended, by exit
# or by the fault ("# fault 6").
#
# After boot 1: mdir/mtype show every file with the expected bytes, both FATs are the same, every
# cluster up to the last usable one is taken and the partial cluster after it is not, the root is
# full, the image size didn't change, and fsck.fat -n finds nothing on the image before and after
# (scripts/tests/lib/fsck-fat.sh: exit 0, only the version and summary lines).
# Boot 2 (same image): filetest.elf verify reads it all back, and copy.elf still runs.
# bin/os.bin must not change.
#
# Env: BOOT_TIMEOUT=60   RUN_TIMEOUT=120   FSCK_FAT=fsck.fat

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
export QEMU_TIMEOUT="${QEMU_TIMEOUT:-600}"
. ./scripts/qemu-lib.sh
# The legacy image is only the disk (legacy-fat-image.py says why): start bin/kernel.bin through Multiboot.
Q_KERNEL=bin/kernel.bin
. ./scripts/tests/lib/fsck-fat.sh

PROGRAM=programs/filetest/build/filetest.elf
BLANK_ELF=programs/blank/build/blank.elf
host_begin file-syscalls "$PROGRAM" "$BLANK_ELF" build/kernel.map
rm -rf "$OUT"/*

IMG="$OUT/file-syscalls.bin"
python3 -B scripts/tests/lib/legacy-fat-image.py labelled "$IMG" > "$OUT/legacy.txt"
CLUSTERS=$(sed -n 's/^clusters=//p' "$OUT/legacy.txt")
size_before=$(stat -c %s "$IMG")
printf 'keep\n' > "$OUT/keep.txt"
printf 'old file contents, longer than the new ones\n' > "$OUT/oldfile.txt"
printf 'read only\n' > "$OUT/ro.txt"
mcopy -i "$IMG" "$PROGRAM" ::FILETEST.ELF
mcopy -i "$IMG" "$OUT/keep.txt" ::KEEP.TXT
mcopy -i "$IMG" "$OUT/oldfile.txt" ::OLDFILE.TXT
mcopy -i "$IMG" "$OUT/ro.txt" ::RO.TXT
mattrib -i "$IMG" +r ::RO.TXT
mmd -i "$IMG" ::SUB
deep=A dirs=(::A)
for ((i = 1; i < 49; i++)); do deep="$deep/A"; dirs+=("::$deep"); done
mmd -i "$IMG" "${dirs[@]}"
mcopy -i "$IMG" "$OUT/keep.txt" "::$deep/TT.TXT"

# fat_info <image>: geometry, the last usable cluster and the FAT state, as shell assignments.
fat_info() {
    python3 - "$1" << 'PY'
import os, struct, sys
path = sys.argv[1]
with open(path, 'rb') as f:
    boot = f.read(512)
    bps, spc, reserved, fats, root_entries, small, _media, spf = struct.unpack_from('<HBHBHHBH', boot, 11)
    total = small or struct.unpack_from('<I', boot, 32)[0]
    root_sector = reserved + fats * spf
    data_sector = root_sector + (root_entries * 32 + bps - 1) // bps
    size = os.path.getsize(path)
    sectors = (size + bps - 1) // bps          # what QEMU reports for the disk
    bpb_max = (total - data_sector) // spc + 1
    max_writable = min((sectors - data_sector) // spc + 1, bpb_max)
    f.seek(reserved * bps); fat1 = f.read(spf * bps)
    f.seek((reserved + spf) * bps); fat2 = f.read(spf * bps)
    f.seek(root_sector * bps); root = f.read(root_entries * 32)
entry = lambda fat, c: struct.unpack_from('<H', fat, 2 * c)[0]
free = [c for c in range(2, max_writable + 1) if entry(fat1, c) == 0]
used_above = [c for c in range(max_writable + 1, bpb_max + 1) if entry(fat1, c) != 0]
print('cluster_bytes=%d' % (spc * bps))
print('image_bytes=%d' % size)
print('total_bytes=%d' % (total * bps))
print('max_writable=%d' % max_writable)
print('free_clusters=%d' % len(free))
print('used_above=%d' % len(used_above))
print('next_entry=%d' % entry(fat1, max_writable + 1))
print('last_entry=%d' % entry(fat1, max_writable))
print('fats_equal=%d' % (fat1 == fat2))
print('root_free=%d' % sum(1 for i in range(root_entries) if root[32 * i] in (0, 0xE5)))
PY
}

# FILLER.BIN leaves 12 free clusters below the last usable one.
fat_info "$IMG" > "$OUT/fixture-fat.txt"
. "$OUT/fixture-fat.txt"
LEAVE=12
truncate -s $(( (free_clusters - LEAVE) * cluster_bytes )) "$OUT/filler.bin"
mcopy -i "$IMG" "$OUT/filler.bin" ::FILLER.BIN
rm -f "$OUT/filler.bin"
fat_info "$IMG" > "$OUT/fixture-fat.txt"
. "$OUT/fixture-fat.txt"
{
    [ "$(stat -c %s "$IMG")" = "$size_before" ] && echo "image size unchanged by mtools"
    [ "$free_clusters" = "$LEAVE" ] && [ "$used_above" = 0 ] && echo "$LEAVE clusters free, none used past cluster $max_writable"
    [ "$fats_equal" = 1 ] && echo "FAT copies equal"
} > "$OUT/fixture.txt"
check "fixture: image size unchanged by mtools"                  "$OUT/fixture.txt" "image size unchanged by mtools" line
check "fixture: $LEAVE free clusters up to cluster $max_writable" "$OUT/fixture.txt" "$LEAVE clusters free, none used past cluster $max_writable" line
check "fixture: FAT copies equal"                                "$OUT/fixture.txt" "FAT copies equal" line
cp "$IMG" "$OUT/fixture.bin"

# The kernel's table of open files (512 pointers): how many are in use.
FD_TABLE=$(awk '$2 == "file_descriptors" && $1 ~ /^0x/ { print $1; exit }' build/kernel.map)
open_files() {
    rm -f "$Q_OUT/fd.bin"
    qemu_cmd "pmemsave $FD_TABLE 2048 \"$Q_OUT/fd.bin\""
    wait_file "$Q_OUT/fd.bin" 2048 || { echo -1; return; }
    od -An -v -tx4 -w4 "$Q_OUT/fd.bin" | awk '$1 != "00000000" { n++ } END { print n + 0 }'
}
# wait_open <n> <seconds>: until the table holds n open files (it changes while a program ends).
wait_open() {
    local deadline=$((SECONDS + $2)) n=-1
    while ((SECONDS < deadline)); do
        n=$(open_files)
        [ "$n" = "$1" ] && { echo "  $1 open files in the kernel's table"; echo "open=$n" >> "$OUT/open-files.txt"; return 0; }
        sleep 0.2
    done
    echo "  the kernel's table still holds $n open files, expected $1"
    echo "open=$n expected=$1" >> "$OUT/open-files.txt"
    return 1
}

# step <tag> <command> [<ends>]: run the command at the shell and wait for its "# end" line (the n-th, for a program
# that starts another copy of itself). Its log lines go to <tag>.log, its exit status to <tag>.status. A step that
# didn't end or reported a "not ok" stops the later ones (an old kernel fails the first one at once).
alive=1
step() {
    local tag="$1" command="$2" ends="${3:-1}"
    [ "$alive" = 1 ] || return 1
    wait_shell "$RUN_TIMEOUT" || { alive=0; return 1; }
    start_program "$command"
    end_program "$RUN_TIMEOUT" "$ends" || alive=0
    cp "$Q_RUN_LOG" "$OUT/$tag.log"
    echo "status=$Q_STATUS" > "$OUT/$tag.status"
    ! grep -q '^not ok' "$OUT/$tag.log" || alive=0
    [ "$alive" = 1 ]
}
# hold_step <tag> <mode>: filetest.elf <mode> opens 16 handles and waits for a key (it says so on the log): the table
# holds them; after the key it ends (hold) or faults (crash) and the table is empty again.
hold_step() {
    local tag="$1" mode="$2" ready
    [ "$alive" = 1 ] || return 1
    wait_shell "$RUN_TIMEOUT" || { alive=0; return 1; }
    ready=$(log_count '^# ready filetest$')
    start_program "filetest.elf $mode"
    if wait_ready filetest $((ready + 1)) "$RUN_TIMEOUT"; then
        wait_open 16 10 || true
        qemu_cmd "sendkey k"
    fi
    end_program "$RUN_TIMEOUT" || alive=0
    cp "$Q_RUN_LOG" "$OUT/$tag.log"
    echo "status=$Q_STATUS" > "$OUT/$tag.status"
    wait_open 0 10 || true
}

echo "file-syscalls: boot 1"
: > "$OUT/open-files.txt"
qemu_start "$IMG" "$OUT/boot1"
if wait_shell "$BOOT_TIMEOUT"; then
    wait_open 0 10 || alive=0
    step write "filetest.elf write" || true
    step copy "copy.elf copied1" || true
    step errors "filetest.elf errors" || true
    step parent "filetest.elf parent" 2 || true
    step nospace "filetest.elf nospace" || true
    step fullroot "filetest.elf fullroot" || true
    hold_step hold hold
    hold_step crash crash
    step after "blank.elf after1" || true
fi
qemu_stop || true
for t in write copy errors parent nospace fullroot hold crash after; do
    [ -f "$OUT/$t.log" ] || : > "$OUT/$t.log"
    [ -f "$OUT/$t.status" ] || echo "status=none" > "$OUT/$t.status"
done

check "no kernel panic (boot 1)"                      "$OUT/boot1/debugcon.log" "$Q_PANIC" absent
tap_check "write: create, write, append, seek, read, truncate, copy" "$OUT/write.log"
tap_check "errors: handles, paths, pointers, operands, 17th open" "$OUT/errors.log"
tap_check "parent: its handle still valid, CHILD.TXT left by the child (the handle was not valid there)" "$OUT/parent.log"
tap_check "nospace: -ENOSPC at the last usable cluster" "$OUT/nospace.log"
tap_check "fullroot: -ENOSPC in a full root"          "$OUT/fullroot.log"
tap_check "hold: 16 handles opened"                   "$OUT/hold.log"
tap_check "crash: 16 handles opened"                  "$OUT/crash.log"
for t in write copy errors nospace fullroot hold after; do
    check "$t: exited with status 0" "$OUT/$t.status" "status=0" line
done
check_that "parent and child both exited with status 0" test "$(grep -cE '^# exit 0 ([^ ]*/)?filetest[.]elf$' "$OUT/parent.log")" = 2
check_that "crash: the #UD ended the program (# fault 6)" grep -q '^# fault 6 ' "$OUT/crash.log"
check "kernel table empty at the idle shell"          "$OUT/open-files.txt"     "open=0" line
grep -c '^open=16$' "$OUT/open-files.txt" > "$OUT/held.txt" || true
grep -c '^open=0$' "$OUT/open-files.txt" > "$OUT/released.txt" || true
check "16 open files while hold and crash run"        "$OUT/held.txt"           "2" line
check "all released after exit and after #UD"         "$OUT/released.txt"       "3" line

# From outside: mtools, the FAT, fsck.fat.
nospace_bytes=$(awk '$1 == "#" && $2 == "nospace" && $3 == "bytes" { print $4 }' "$OUT/nospace.log" 2> /dev/null || true)
fat_info "$IMG" > "$OUT/written-fat.txt"
{
    . "$OUT/written-fat.txt"
    python3 -c 'import sys
d = bytes(((i * 7 + i // 251) & 0xFF) for i in range(70000)) + b"tail\n"
open(sys.argv[1], "wb").write(d)' "$OUT/expect-data.bin"
    mdir -i "$IMG" :: > "$OUT/mdir.txt" 2>&1 && echo "mdir lists the image"
    mtype -i "$IMG" ::DATA.BIN > "$OUT/got-data.bin" && cmp -s "$OUT/got-data.bin" "$OUT/expect-data.bin" && echo "DATA.BIN as written"
    [ "$(mtype -i "$IMG" ::OLDFILE.TXT)" = "new" ] && echo "OLDFILE.TXT truncated and rewritten"
    mcopy -n -i "$IMG" ::COPY.ELF "$OUT/got-copy.elf" && cmp -s "$OUT/got-copy.elf" "$BLANK_ELF" && echo "COPY.ELF is blank.elf"
    [ "$(mtype -i "$IMG" ::SUB/NOTE.TXT)" = "note" ] && echo "SUB/NOTE.TXT as written"
    [ "$(mtype -i "$IMG" ::CHILD.TXT)" = "child" ] && echo "CHILD.TXT as written"
    [ "$(mtype -i "$IMG" ::SCRATCH.TXT)" = "const+more+root" ] && echo "SCRATCH.TXT as written"
    [ "$(mtype -i "$IMG" ::KEEP.TXT)" = "keep" ] && echo "KEEP.TXT untouched"
    [ "$(mtype -i "$IMG" "::$deep/TT.TXT")" = "keep" ] && echo "the deep TT.TXT untouched"
    [ "$(mtype -i "$IMG" ::RO.TXT)" = "read only" ] && echo "RO.TXT untouched"
    big=$(awk '$1 == "BIG" && $2 == "BIN" { print $3 }' "$OUT/mdir.txt")
    [ -n "$nospace_bytes" ] && [ "$big" = "$nospace_bytes" ] && echo "BIG.BIN holds the $nospace_bytes bytes written before -ENOSPC"
    [ "$fats_equal" = 1 ] && echo "FAT copies equal"
    [ "$free_clusters" = 0 ] && [ "$last_entry" != 0 ] && echo "every cluster up to $max_writable allocated"
    [ "$used_above" = 0 ] && [ "$next_entry" = 0 ] && echo "nothing allocated past cluster $max_writable"
    [ "$root_free" = 0 ] && echo "root directory full"
    [ "$(stat -c %s "$IMG")" = "$size_before" ] && echo "image size unchanged"
} > "$OUT/outside.txt" 2>&1 || true
check "mtools: DATA.BIN bytes"                        "$OUT/outside.txt" "DATA.BIN as written" line
check "mtools: OLDFILE.TXT is \"new\""                "$OUT/outside.txt" "OLDFILE.TXT truncated and rewritten" line
check "mtools: COPY.ELF equals blank.elf"             "$OUT/outside.txt" "COPY.ELF is blank.elf" line
check "mtools: SUB/NOTE.TXT"                          "$OUT/outside.txt" "SUB/NOTE.TXT as written" line
check "mtools: CHILD.TXT"                             "$OUT/outside.txt" "CHILD.TXT as written" line
check "mtools: SCRATCH.TXT (failed writes added nothing)" "$OUT/outside.txt" "SCRATCH.TXT as written" line
check "mtools: KEEP.TXT untouched (no truncate at -EMFILE)" "$OUT/outside.txt" "KEEP.TXT untouched" line
check "mtools: the 107-byte path's file untouched"    "$OUT/outside.txt" "the deep TT.TXT untouched" line
check "mtools: RO.TXT untouched"                      "$OUT/outside.txt" "RO.TXT untouched" line
check "mtools: BIG.BIN size is what was written"      "$OUT/outside.txt" "BIG.BIN holds the $nospace_bytes bytes written before -ENOSPC" line
check "FAT copies equal after the writes"             "$OUT/outside.txt" "FAT copies equal" line
check "every cluster up to the last usable one used"  "$OUT/outside.txt" "every cluster up to $max_writable allocated" line
check "the partial cluster after it never used"       "$OUT/outside.txt" "nothing allocated past cluster $max_writable" line
check "root directory full"                           "$OUT/outside.txt" "root directory full" line
check "image size unchanged by the writes"            "$OUT/outside.txt" "image size unchanged" line

fsck_clean "fsck.fat: the fixture is clean"   "$OUT/fixture.bin" "$CLUSTERS" "$OUT/fsck-fixture.log"
fsck_clean "fsck.fat: clean after the writes" "$IMG"              "$CLUSTERS" "$OUT/fsck-written.log"

echo "file-syscalls: boot 2 (same image)"
alive=1
if tap_verdict "$OUT/write.log" > /dev/null; then
    qemu_start "$IMG" "$OUT/boot2"
    if wait_shell "$BOOT_TIMEOUT"; then
        step verify "filetest.elf verify" || true
        step copy2 "copy.elf copied2" || true
    fi
    qemu_stop || true
fi
for t in verify copy2; do
    [ -f "$OUT/$t.log" ] || : > "$OUT/$t.log"
    [ -f "$OUT/$t.status" ] || echo "status=none" > "$OUT/$t.status"
done
tap_check "boot 2: everything reads back after a reboot" "$OUT/verify.log"
check "boot 2: filetest verify exited with status 0"  "$OUT/verify.status" "status=0" line
check "boot 2: copy.elf still runs (status 0)"        "$OUT/copy2.status"  "status=0" line
check "no kernel panic (boot 2)"                      "$OUT/boot2/debugcon.log" "$Q_PANIC" absent

check_image_unchanged
finish file-syscalls
