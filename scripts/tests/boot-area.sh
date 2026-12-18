#!/usr/bin/env bash
#
# The boot sector reads the whole kernel area, in as many ATA commands as it takes, and stops on a
# drive error. The area is RESERVED_SECTORS - 1 sectors; one READ SECTORS command moves at most 255,
# so this needs more than one command.
#
# Image 1 (full): a copy of bin/os.bin whose kernel area (sectors 1..KERNEL_SECTORS) is bin/kernel.bin
# followed by padding that fills the area exactly. Every padding sector is stamped with its own LBA
# in all 128 dwords, so a read that lands one sector off, in any chunk, differs from the file. QEMU
# starts stopped with its gdbstub on a Unix socket; scripts/tests/lib/boot_area.py breaks at
# KERNEL_LOAD_ADDRESS (the far jump's target: no kernel code has run) and compares the loaded window
# with the file byte for byte, and the bytes after it must be zero (reading one sector too many
# pulls in FAT 1). Then the debugger leaves and the shell must reach its ready marker.
# Image 2 (error): the same image behind QEMU's blkdebug, which fails the read of one LBA in the
# second chunk (the IDE drive reports the error in its status). The boot must stop: the top left
# screen cell pair shows white-on-red "BE" (the boot error marker; the screen is the feature here)
# and the kernel never starts, so its debug log has no ready marker.
#
# Needs python3. Env: BOOT_TIMEOUT=60 (seconds to wait for the shell or the marker)

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/boot-area
rm -rf "$OUT"
mkdir -p "$OUT"
command -v python3 > /dev/null || { echo "boot-area: python3 not found" >&2; exit 1; }
for f in bin/os.bin bin/kernel.bin build/config/rorthox-config.inc; do
    [ -f "$f" ] || { echo "boot-area: $f not found, run 'make all' first" >&2; exit 1; }
done
cfg() { sed -n "s/^%define $1 \([0-9]*\)\$/\1/p" build/config/rorthox-config.inc; }
SECTORS=$(cfg KERNEL_SECTORS)
SECTOR_SIZE=$(cfg SECTOR_SIZE)
ATA_MAX=255
hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)

# The kernel file, padded with LBA-stamped sectors to fill the area: sector n of the disk (LBA n,
# the area starts at LBA 1) holds n in every dword.
python3 -B - "$SECTORS" "$SECTOR_SIZE" bin/kernel.bin "$OUT/area.bin" << 'PY'
import struct, sys
sectors, size = int(sys.argv[1]), int(sys.argv[2])
kernel = open(sys.argv[3], "rb").read()
used = -(-len(kernel) // size)
if used > sectors:
    sys.exit("the kernel does not fit the area")
area = kernel + bytes(used * size - len(kernel))
for lba in range(1 + used, 1 + sectors):
    area += struct.pack("<I", lba) * (size // 4)
open(sys.argv[4], "wb").write(area)
PY
echo "$((SECTORS > ATA_MAX)) $(wc -c < "$OUT/area.bin")" > "$OUT/area.txt"
echo "  kernel area: $SECTORS sectors, in $(( (SECTORS + ATA_MAX - 1) / ATA_MAX )) ATA commands"
check "the kernel area needs more than one ATA command" "$OUT/area.txt" "1 $((SECTORS * SECTOR_SIZE))" line

make_image() { # <name>: copy of os.bin with the padded kernel area
    cp bin/os.bin "$OUT/$1.img"
    dd if="$OUT/area.bin" of="$OUT/$1.img" bs="$SECTOR_SIZE" seek=1 conv=notrunc status=none
}

GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)

echo "boot-area: full area, compared at the kernel's first instruction"
make_image full
QEMU_FLAGS="-S -gdb unix:$GDB_DIR/gdb,server=on,wait=off" qemu_start "$OUT/full.img" "$OUT/full"
if python3 -B scripts/tests/lib/boot_area.py "$GDB_DIR/gdb" "$OUT/area.bin" "$OUT/full/rsp-result.txt" \
    > "$OUT/full/rsp.log" 2>&1; then status=0; else status=$?; fi
sed 's/^/  /' "$OUT/full/rsp.log"
echo "exit=$status" > "$OUT/full/rsp-status.txt"
if wait_shell "$BOOT_TIMEOUT"; then echo ready > "$OUT/full/shell.txt"; else echo "not ready" > "$OUT/full/shell.txt"; fi
qemu_stop || true
r="$OUT/full/rsp-result.txt"
check "debugger session finished without errors"        "$OUT/full/rsp-status.txt" "exit=0" line
check "the boot sector reached the kernel"              "$r" "PASS at_load_address" line
check "every sector of the area loaded, none shifted"   "$r" "PASS window_equals_file" line
check "nothing loaded past the area"                    "$r" "PASS after_window_zero" line
check "the shell comes up from the full area"           "$OUT/full/shell.txt" "ready" line

# A read error on one LBA of the second chunk (LBAs 256 .. 510 of a 511-sector area).
BAD_LBA=$((ATA_MAX + 1 + (SECTORS - ATA_MAX) / 2))
cat > "$OUT/blkdebug.cfg" << EOF
[inject-error]
event = "read_aio"
iotype = "read"
errno = "5"
sector = "$BAD_LBA"
once = "on"
EOF
echo "boot-area: read error at LBA $BAD_LBA"
make_image error
Q_DRIVE_FILE="blkdebug:$OUT/blkdebug.cfg:$OUT/error.img"
qemu_start "$OUT/error.img" "$OUT/error"
unset Q_DRIVE_FILE
marker=none
for ((i = 0; i < BOOT_TIMEOUT * 4; i++)); do
    screen_dump "$OUT/error/screen.bin"
    if [ "$(vga_cells "$OUT/error/screen.bin" 0 0 2 | awk '{ print substr($1, 1, 2) substr($2, 1, 2) }')" = "4245" ]; then marker=BE; break; fi
    qemu_running || break
    sleep 0.25
done
echo "$marker" > "$OUT/error/marker.txt"
qemu_stop || true
check "a read error in the second chunk stops the boot with the BE marker" "$OUT/error/marker.txt" "BE" line
check "the kernel never started"                        "$OUT/error/debugcon.log" "# ready shell" absent
rm -rf "$GDB_DIR"
[ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
check "bin/os.bin not changed by the test"              "$OUT/image.txt" "unchanged" line
finish boot-area
