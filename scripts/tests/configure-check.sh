#!/usr/bin/env bash
#
# configure.sh --check and the check in front of the toolchain build, in a sandbox, without a build,
# a download or sudo. PATH is a directory of stubs (every tool the check names, `exit 0`) and
# symlinks to the real utilities the script itself uses; python3 is a wrapper that runs the real one
# with -S, so only PYTHONPATH decides whether kconfiglib (a fake module: VERSION 14 or 13) imports.
# curl, sudo and apt-get are stubs that leave a marker and fail.
#
# 1. everything present: exit 0, no "missing:" line (no ISO tools are on PATH: they never fail it);
# 2. one tool, three tools, the cross compiler missing: exit 1, one "missing:" line naming exactly
#    those tools; kconfiglib absent or too old: {kconfiglib}; no python3: {python3, kconfiglib};
# 3. the miss message carries the apt-get line of the script's header;
# 4. --check creates nothing (no directory, no file); an unknown argument exits 2, creating nothing;
# 5. the default run checks before it downloads: a missing OS tool (with or without a missing
#    toolchain build tool) stops it with the one line, nothing built (no curl call, no SRC_DIR); with
#    every tool but the cross compiler it goes on to download; --toolchain-only does not look for the
#    OS tools; no case ever ran sudo or apt-get.
# Checks compare the set of names on the line and exit statuses, not the wording around them.

set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1
OUT=${RORTHOX_TEST_ROOT:-build/tests}/configure-check
rm -rf "$OUT"
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
CONFIGURE=$PWD/configure.sh
BASH=$(command -v bash)
REAL_PYTHON=$(command -v python3)
failures=0
ok() { echo "  ok   $1"; }
fail() { echo "  FAIL $1"; failures=$((failures + 1)); }
expect() { if eval "$2"; then ok "$1"; else fail "$1"; fi; }

QBIN="qemu-sys""tem-i386"   # only a name to hide from the sandbox, never started
OS_TOOLS="make gcc python3 nasm mcopy mmd mattrib fsck.fat $QBIN"
BUILD_TOOLS="gcc g++ make bison flex makeinfo tar xz sha256sum curl"
REAL="bash sed grep awk head tail tr cat dirname basename nproc mkdir rm cp mv ls sort cut env date
      readlink realpath uniq wc tee chmod touch ln find expr sleep mktemp xargs"

# sandbox <missing tool>...: a fresh $SB with the PATH directory, without the named tools.
sandbox() {
    SB=$OUT/sb; rm -rf "$SB"
    mkdir -p "$SB/bin" "$SB/marks" "$SB/home" "$SB/none" "$SB/kc14" "$SB/kc13"
    local t r
    for r in $REAL; do
        p=$(command -v "$r") && ln -s "$(readlink -f "$p")" "$SB/bin/$r"
    done
    for t in $OS_TOOLS $BUILD_TOOLS i686-elf-gcc; do   # (a stub replaces a symlink, never writes through it)
        rm -f "$SB/bin/$t"; printf '#!/bin/sh\nexit 0\n' > "$SB/bin/$t"
    done
    for t in curl sudo apt-get; do
        printf '#!/bin/sh\n: > "%s/marks/%s"\nexit 1\n' "$SB" "$t" > "$SB/bin/$t"
    done
    printf '#!/bin/sh\nexec %s -S "$@"\n' "$REAL_PYTHON" > "$SB/bin/python3"
    echo 'VERSION = (14, 0, 0)' > "$SB/kc14/kconfiglib.py"
    echo 'VERSION = (13, 0, 0)' > "$SB/kc13/kconfiglib.py"
    for t in $OS_TOOLS $BUILD_TOOLS i686-elf-gcc curl sudo apt-get; do chmod +x "$SB/bin/$t"; done
    for t in "$@"; do rm -f "$SB/bin/$t"; done
}

# run <name> <PYTHONPATH dir> <configure.sh argument>...: status in $status, output in $OUT/<name>.txt,
# $names = the sorted names on the "missing:" line, $lines = the number of such lines.
run() {
    local name=$1 py=$2; shift 2
    ( cd "$SB/home" && timeout 120 env -i HOME="$SB/home" PATH="$SB/bin" PYTHONPATH="$py" \
        PREFIX="$SB/prefix" SRC_DIR="$SB/src" CROSS_TARGET=i686-elf \
        "$BASH" "$CONFIGURE" "$@" ) > "$OUT/$name.txt" 2>&1
    status=$?
    lines=$(grep -c '^missing:' "$OUT/$name.txt")
    names=$(sed -n 's/^missing:[ ]*//p' "$OUT/$name.txt" | tr -s ' ' '\n' | sort | tr '\n' ' ')
    names=${names% }
}
# missed <status> <name>...: the last run exited with <status> and named exactly these tools.
missed() {
    local want=$1; shift
    local want_set; want_set=$(printf '%s\n' "$@" | sort | tr '\n' ' ')
    [ "$status" = "$want" ] && [ "$lines" = 1 ] && [ "$names" = "${want_set% }" ] || { echo "    status=$status lines=$lines names='$names'"; false; }
}
clean() { [ ! -e "$SB/src" ] && [ ! -e "$SB/prefix" ] && [ -z "$(ls "$SB/marks")" ]; }
untouched() { [ ! -e "$SB/marks/sudo" ] && [ ! -e "$SB/marks/apt-get" ]; }
snapshot() { (cd "$SB" && find . -not -path './marks/*' | sort); }

echo "# --check"
sandbox; snapshot > "$OUT/before.txt"
run all "$SB/kc14" --check
expect "all tools present: exit 0 and no missing line" '[ $status = 0 ] && [ $lines = 0 ]'
expect "--check leaves no file or directory behind" 'snapshot | cmp -s - "$OUT/before.txt"'
expect "no sudo, apt-get or download" 'untouched && clean'

sandbox nasm; run one "$SB/kc14" --check
expect "nasm missing: exactly nasm" 'missed 1 nasm'
expect "the miss message has the header's apt-get line" \
    'l=$(grep -m1 -o "sudo apt-get install.*" "$CONFIGURE"); [ -n "$l" ] && grep -qF -- "$l" "$OUT/one.txt"'
expect "nothing created, no sudo or apt-get" 'untouched && clean'

sandbox mattrib fsck.fat "$QBIN"; run three "$SB/kc14" --check
expect "three missing: exactly those three on one line" 'missed 1 mattrib fsck.fat "$QBIN"'

sandbox i686-elf-gcc; run cross "$SB/kc14" --check
expect "the cross compiler missing: exactly it" 'missed 1 i686-elf-gcc'
sandbox mcopy mmd make; run mtools "$SB/kc14" --check
expect "mcopy, mmd and make missing: exactly those" 'missed 1 mcopy mmd make'

sandbox; run old "$SB/kc13" --check
expect "kconfiglib 13: exactly kconfiglib" 'missed 1 kconfiglib'
run none "$SB/none" --check
expect "kconfiglib absent: exactly kconfiglib" 'missed 1 kconfiglib'
sandbox python3; run nopython "$SB/kc14" --check
expect "python3 missing: python3 and kconfiglib" 'missed 1 python3 kconfiglib'
expect "nothing created, no sudo or apt-get" 'untouched && clean'

sandbox; snapshot > "$OUT/before.txt"; run unknown "$SB/kc14" --no-such-flag
expect "an unknown argument exits 2 and creates nothing" '[ $status = 2 ] && clean && snapshot | cmp -s - "$OUT/before.txt"'

echo "# default run"
sandbox nasm; run stop "$SB/kc14"
expect "OS tool missing: exit 1 with that one name" 'missed 1 nasm'
expect "it stopped before downloading or creating anything" 'clean && untouched'
sandbox nasm bison; run both "$SB/kc14"
expect "OS tool and toolchain tool missing: one line names both" 'missed 1 nasm bison'
expect "that run built nothing either" 'clean && untouched'
sandbox; run kconf "$SB/kc13"
expect "kconfiglib 13 stops the default run too" 'missed 1 kconfiglib && clean'

sandbox i686-elf-gcc; run build "$SB/kc14"
expect "every tool but the cross compiler: no missing line, it goes on to download" \
    '[ $lines = 0 ] && [ -e "$SB/marks/curl" ] && untouched'
sandbox nasm mcopy; run only "$SB/none" --toolchain-only
expect "--toolchain-only does not look for the OS tools" '[ $lines = 0 ] && [ -e "$SB/marks/curl" ] && untouched'
sandbox bison; run tc "$SB/kc14" --toolchain-only
expect "--toolchain-only still stops for a missing build tool" '[ $status != 0 ] && [ ! -e "$SB/marks/curl" ] && clean'

if [ "$failures" -ne 0 ]; then
    echo "configure-check: $failures check(s) failed" >&2
    exit 1
fi
echo "configure-check: all checks passed"
