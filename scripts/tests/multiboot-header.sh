#!/usr/bin/env bash
# Check the flat kernel's Multiboot 1 header and bootstrap bounds without booting.
# Needs python3 and the outputs of make all; no GRUB tools or QEMU required.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${RORTHOX_TEST_ROOT:-build/tests}/multiboot-header
mkdir -p "$OUT"
[ -f build/config/rorthox-config.env ] || { echo "multiboot-header: run 'make all' first" >&2; exit 1; }
. build/config/rorthox-config.env
# The object that holds the header: the i686 bootstrap, or the x86-64 kernel's 32-bit entry.
case $RORTHOX_ARCH in
    x86_64) bootstrap=build/arch/x86_64/boot32.asm.o ;;
    *) bootstrap=build/arch/i686/kernel.asm.o ;;
esac
python3 -B scripts/tests/lib/multiboot_header.py \
    bin/kernel.bin build/kernel.map build/config/rorthox-config.inc "$bootstrap" \
    2>&1 | tee "$OUT/check.log"
