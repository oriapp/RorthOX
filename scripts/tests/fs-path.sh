#!/usr/bin/env bash
#
# Paths for the file calls. Host checks of the real file.c, pparser.c, fat16.c and streamer.c on
# the image disk model (scripts/tests/host/fat-image.c), with bin/os.bin as the disk:
#
#   legacy matrix  scripts/tests/host/fs-path-legacy.c prints what file_validate_path,
#                  pathparser_parse, fopen_status (r, w, a, x) and file_open (modes 0-3) give for
#                  about 1100 paths (every byte at four places in a name, the 8.3 lengths, 104-112
#                  characters around the 108-byte limit, bad drives, separators, dots, spaces); it
#                  must equal scripts/tests/host/fs-path-legacy.txt byte for byte, the matrix of
#                  the code before the extended paths, with nothing leaked and no crash (one line
#                  changed since: file_open of the root "0:/" is -EISDIR, mode 3 still -EINVARG);
#   extended       scripts/tests/host/fs-path.c checks pathparser_parse_extended and the open
#                  policies: 260 bytes with the NUL, components of 1-255 characters, at most 128,
#                  no empty, "." or ".." components, the character rules for every byte, inputs
#                  that end right before an unreadable page (also 260 bytes with no NUL), one
#                  allocation per path and none for a refused one, allocation failures, and an
#                  extended FAT open for writing or appending that is -EUNIMP without touching
#                  the disk (reading by long name works since the extended lookup exists).
#
# Built with AddressSanitizer. Env: HOST_CC=cc
#      HOST_OPT=-O0 (the host check's optimization)

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
host_begin fs-path scripts/tests/host/fs-path-legacy.txt

# fs_build <name> <source>: the host check with the kernel's path, VFS and FAT code.
fs_build() {
    host_build "$1" $HOST_ASAN -- "$2" scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
        kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c
}

echo "fs-path: the legacy path matrix"
legacy_status="not built"
if fs_build legacy scripts/tests/host/fs-path-legacy.c; then
    if ASAN_OPTIONS=detect_leaks=0 "$OUT/host-legacy" bin/os.bin > "$OUT/legacy-matrix.txt" 2> "$OUT/legacy-check.log"; then
        legacy_status=0
    else
        legacy_status=$?
    fi
    if diff scripts/tests/host/fs-path-legacy.txt "$OUT/legacy-matrix.txt" > "$OUT/legacy-diff.txt"; then
        echo same > "$OUT/legacy-same.txt"
    else
        echo different > "$OUT/legacy-same.txt"
        echo "  the matrix differs (expected <, got >):"
        head -n 20 "$OUT/legacy-diff.txt" | sed 's/^/  /'
    fi
    echo "  $(wc -l < "$OUT/legacy-matrix.txt") paths"
fi
echo "exit=$legacy_status" > "$OUT/legacy-status.txt"
check "legacy matrix built and exited with status 0"  "$OUT/legacy-status.txt" "exit=0" line
check "legacy matrix equals the recorded one"          "$OUT/legacy-same.txt"   "same" line

echo "fs-path: host check of the extended paths"
host_check check $HOST_ASAN -- scripts/tests/host/fs-path.c scripts/tests/host/fat-image.c "${HOST_BASE_FILES[@]}" \
    kernel/fs/fat/fat16.c kernel/fs/fat/vfat.c -- bin/os.bin
check "host check: every case passed"              "$HOST_LOG"  "fs-path host check: 0 of 6 cases failed" line
host_cases "host check" checks "known answers" "refusals" "characters" "lengths" "allocation" "fail closed"

host_end
