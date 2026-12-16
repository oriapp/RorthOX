#!/usr/bin/env bash
#
# loglevel= on the Multiboot command line (kernel/boot/args.c, kernel/boot/cmdline.c) sets the kernel
# log's console level for the rest of the boot. Host check first (scripts/tests/host/boot-args.c: the
# parser and the reader of the Multiboot information on fixed and 10,000 random lines, under ASan and
# UBSan), then boots of bin/kernel.bin through QEMU's Multiboot loader (-kernel, -append) with
# bin/os.bin as the disk, each until the shell is ready. Only the level letters and subsystems of the
# kernel's log lines on the debug port are read (I info, W warn, D debug), never their text. The
# build's level is KLOG_CONSOLE_LEVEL from rorthox-config.env; warnings are counted for the boot
# subsystem only (kernel/boot/args.c), so a warning elsewhere on the way to the shell changes nothing:
#   no -append                       the build's level: info and debug lines as it says, no boot warning
#   loglevel=debug                   debug lines too
#   x loglevel=bogus loglevel=err    a leading word and a bad value don't stop the last valid word:
#                                    no info lines, and no warnings at all (the bad value's is hidden too)
#   loglevel=bogus                   the build's level stays and one boot warning says so
#   loglevel=bogus loglevel=warn     that warning, but no info lines
#   kernel named loglevel=debug      QEMU puts the -kernel path first; with this name the argument is
#                                    the first word, as GRUB 2 passes it (it drops the path): debug lines
# The "no info lines" checks rely on no info line being logged before boot_args_init (kernel.c).
# The boot sector path (no command line) keeps the build's level; serial-console.sh sees its info line.
#
# Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
. ./scripts/qemu-lib.sh

host_begin boot-args bin/kernel.bin
host_check boot-args $HOST_UBSAN -- scripts/tests/host/boot-args.c kernel/boot/cmdline.c kernel/boot/args.c
host_cases "boot-args" checks parse copy init random

ROOT=$(pwd)
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
cp bin/os.bin "$OUT/disk.bin"

# boot <name> [<append>]: boot the kernel (Q_KERNEL) with that command line, wait for the shell, keep
# "<level letter> <subsystem>:" of the kernel's log lines in $OUT/<name>/levels, one per line.
boot() {
    local name="$1"
    if [ $# -ge 2 ]; then Q_APPEND="$2"; else unset Q_APPEND; fi
    echo "boot-args: $name"
    qemu_start "$OUT/disk.bin" "$OUT/$name"
    wait_shell "$BOOT_TIMEOUT" || check_failed "$name: the shell became ready"
    qemu_stop || true
    klog_lines "$OUT/$name/debugcon.log" | awk '{ print $1, $3 }' > "$OUT/$name/levels"
}
# count <name> <letter>: how many lines of that level the boot logged.
count() { grep -c "^$2 " "$OUT/$1/levels" || true; }
# boot_warnings <name>: how many warnings of the boot subsystem the boot logged.
boot_warnings() { grep -cx "W boot:" "$OUT/$1/levels" || true; }
# at_build_level <name> <label>: info and debug lines as the build's level says (KLOG_INFO 2, KLOG_DEBUG 3).
at_build_level() {
    local op
    if [ "$KLOG_CONSOLE_LEVEL" -ge 2 ]; then op=-gt; else op=-eq; fi
    check_that "$2: info lines as the build's level says" test "$(count "$1" I)" $op 0
    if [ "$KLOG_CONSOLE_LEVEL" -ge 3 ]; then op=-gt; else op=-eq; fi
    check_that "$2: debug lines as the build's level says" test "$(count "$1" D)" $op 0
}
# warnings_shown: 1 when the build's level shows warnings (KLOG_WARN 1), else 0.
warnings_shown() { if [ "$KLOG_CONSOLE_LEVEL" -ge 1 ]; then echo 1; else echo 0; fi; }

# QEMU puts this path as given in front of -append: relative, so a long checkout path can't fill the
# kernel's 127 bytes.
Q_KERNEL=bin/kernel.bin
boot none
at_build_level none "none"
check_that "none: no boot warning" test "$(boot_warnings none)" = 0

boot debug "loglevel=debug"
check_that "loglevel=debug: debug lines" test "$(count debug D)" -gt 0
check_that "loglevel=debug: info lines" test "$(count debug I)" -gt 0

boot err "x loglevel=bogus loglevel=err"
check_that "x loglevel=bogus loglevel=err: no info lines" test "$(count err I)" = 0
check_that "x loglevel=bogus loglevel=err: no warnings" test "$(count err W)" = 0
check_that "x loglevel=bogus loglevel=err: no debug lines" test "$(count err D)" = 0

boot bogus "loglevel=bogus"
at_build_level bogus "loglevel=bogus"
check_that "loglevel=bogus: one boot warning (none if the build's level hides warnings)" \
    test "$(boot_warnings bogus)" = "$(warnings_shown)"

boot warn "loglevel=bogus loglevel=warn"
check_that "loglevel=bogus loglevel=warn: one boot warning" test "$(boot_warnings warn)" = 1
check_that "loglevel=bogus loglevel=warn: no info lines" test "$(count warn I)" = 0

# The argument as the first word: a kernel file named loglevel=debug, started from its directory.
mkdir -p "$OUT/first-dir"
ln -sfn "$ROOT/bin/kernel.bin" "$OUT/first-dir/loglevel=debug"
cd "$OUT/first-dir"
Q_KERNEL="loglevel=debug"
boot first
cd "$ROOT"
check_that "loglevel=debug as the first word: debug lines" test "$(count first D)" -gt 0

for name in none debug err bogus warn first; do
    check "$name: no kernel panic" "$OUT/$name/debugcon.log" "$Q_PANIC" absent
done
host_end
