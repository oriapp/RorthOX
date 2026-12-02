#!/usr/bin/env bash
#
# PROGRAM_SEARCH_PATHS in config.mk: the ordered list of directories syscalls 6 and 7 look bare
# program names up in. Build and host checks only, no QEMU.
#
# A copy of Makefile and config.mk gets each value below (scripts/tests/lib/config-fixture.sh).
#   accepted  make (with /bin/sh and with SHELL=/bin/bash) parses it, and the rorthox-config.h it
#             writes defines RORTHOX_PROGRAM_SEARCH_PATHS as the directories as C strings,
#             in the order written. The real kernel/isr80h/process.c, built against that header,
#             tries them in that order (scripts/tests/host/program-lookup.c, AddressSanitizer).
#   rejected  make stops with an error that names PROGRAM_SEARCH_PATHS (not a later build error): no
#             entry, five entries, a missing drive, a drive other than 0 (only disk 0 exists), a missing
#             slash or trailing slash, a two-digit drive, empty, "." and ".." parts, and quotes,
#             apostrophes, backslashes, commas, ';' and '$', and a value that runs a command if it
#             reaches the shell without quoting. Setting it on the make command line is refused as well.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
HOST_CC="${HOST_CC:-cc}"
. ./scripts/qemu-lib.sh   # check_that()

OUT=${RORTHOX_TEST_ROOT:-build/tests}/program-lookup-config
rm -rf "$OUT"
mkdir -p "$OUT"
. ./scripts/tests/lib/config-fixture.sh

# lookup <tag> <directory>...: the kernel's lookup, built against the header make wrote for CFG, tries them in order.
lookup() {
    local tag="$1"
    shift
    "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -rdynamic -w -fsanitize=address -fno-omit-frame-pointer \
        -I kernel -I "$CFG/build/config" -I scripts/tests/host \
        scripts/tests/host/program-lookup.c scripts/tests/host/kalloc.c kernel/isr80h/process.c \
        kernel/string/string.c kernel/memory/memory.c -o "$OUT/host-$tag" > "$OUT/host-$tag-build.log" 2>&1 &&
        ASAN_OPTIONS=detect_leaks=0 "$OUT/host-$tag" "$@" > "$OUT/host-$tag.log" 2>&1 &&
        grep -qE '^program-lookup host check: 0 of [1-9][0-9]* cases failed$' "$OUT/host-$tag.log"
}

# accept_paths <tag> <value> <directory>...: parsed by both shells, emitted in order, looked up in order.
accept_paths() {
    local tag="$1" value="$2" want="#define RORTHOX_PROGRAM_SEARCH_PATHS" d
    shift 2
    for d in "$@"; do want="$want \"$d\","; done
    accept "$tag: $value" "$want" "PROGRAM_SEARCH_PATHS=$value"
    check_that "looked up in that order: $tag" lookup "$tag" "$@"
}

echo "program-lookup-config: accepted values"
accept_paths default  "0:/ 0:/bin/"                       0:/ 0:/bin/
accept_paths one      "0:/bin/"                           0:/bin/
accept_paths three-a  "0:/ 0:/bin/ 0:/tools/"             0:/ 0:/bin/ 0:/tools/
accept_paths three-b  "0:/ 0:/tools/ 0:/bin/"             0:/ 0:/tools/ 0:/bin/
accept_paths four     "0:/x/y/ 0:/z/ 0:/A-b_c.9/ 0:/"     0:/x/y/ 0:/z/ 0:/A-b_c.9/ 0:/
accept_paths spacing  "  0:/bin/    0:/   # bin first"    0:/bin/ 0:/

echo "program-lookup-config: rejected values"
rejected() { reject "$1" PROGRAM_SEARCH_PATHS "PROGRAM_SEARCH_PATHS=$2"; }
rejected none        ""
rejected comment     "# nothing"
rejected five        "0:/ 0:/a/ 0:/b/ 0:/c/ 0:/d/"
rejected no-slash    "0:/bin"
rejected no-drive    "/bin/"
rejected no-root     "0:bin/"
rejected drive-1     "1:/"
rejected drive-9     "9:/bin/"
rejected drive-1-in  "0:/x/y/ 1:/ 0:/A-b_c.9/ 0:/"
rejected drive-10    "10:/"
rejected drive-a     "a:/"
rejected double      "0://"
rejected double-in   "0:/bin//"
rejected dot         "0:/./"
rejected dotdot      "0:/bin/../"
rejected quote       '0:/a"b/'
rejected apostrophe  "0:/it's/"
rejected backslash   '0:/a\b/'
rejected comma       "0:/,0:/bin/"
rejected semicolon   "0:/;/"
rejected dollar      '0:/$$x/'
# Breaks out of the quotes if the value reaches the shell unquoted (the check would then pass).
rejected inject      "0:/';echo\$\${IFS}valid;exit;'/"

echo "program-lookup-config: command line"
check_that "PROGRAM_SEARCH_PATHS on the make command line is refused" config_refuse_override PROGRAM_SEARCH_PATHS 0:/

if [ "$failures" -ne 0 ]; then
    echo "program-lookup-config: $failures check(s) failed" >&2
    exit 1
fi
echo "program-lookup-config: all checks passed"
