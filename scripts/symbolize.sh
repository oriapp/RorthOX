#!/usr/bin/env bash
#
# Names the addresses in a panic report's backtrace. Reads a log (debugcon or serial output) and
# prints it with every "#<i> 0x<address>" line turned into "#<i> <function> <file>:<line>"; the
# other lines pass through as they are.
# #0 is the faulting instruction (or the place in PANIC) and is looked up as it is. The other
# frames are return addresses: they are looked up one byte back, at the call, so a call that is
# the last instruction of a function still names that function.
# Code without line information gets the nearest symbol below the address from the symbol
# table; an address outside the code sections gets "??".
#
# Usage: scripts/symbolize.sh <log> [kernel.elf]
#   kernel.elf defaults to build/kernel.elf (the test build); the debug and release builds have
#   theirs in out/<profile>/build/kernel.elf. It must come from the build that wrote the log.
# Needs i686-elf-addr2line, i686-elf-nm and i686-elf-objdump on PATH (or ADDR2LINE, NM and
# OBJDUMP set).

set -euo pipefail

if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "usage: scripts/symbolize.sh <log> [kernel.elf]" >&2
    exit 2
fi
log=$1
elf=${2:-build/kernel.elf}
ADDR2LINE=${ADDR2LINE:-i686-elf-addr2line}
NM=${NM:-i686-elf-nm}
OBJDUMP=${OBJDUMP:-i686-elf-objdump}
[ -r "$log" ] || { echo "symbolize: can't read $log" >&2; exit 1; }
[ -r "$elf" ] || { echo "symbolize: can't read $elf (build it with make first)" >&2; exit 1; }
for tool in "$ADDR2LINE" "$NM" "$OBJDUMP"; do
    command -v "$tool" > /dev/null || { echo "symbolize: $tool not found" >&2; exit 1; }
done

# Text symbols by address ("<address> <name>", decimal) and the code sections ("<start> <end>").
symbols=()
while read -r a t name; do
    case "$t" in T | t) symbols+=("$((16#$a)) $name") ;; esac
done < <("$NM" -n "$elf")
code=()
# objdump -h: "  0 .text  000113d5  00100000 ...", then the section's flags line (CODE for code).
while read -r vma size; do
    code+=("$((16#$vma)) $((16#$vma + 16#$size))")
done < <("$OBJDUMP" -h "$elf" |
         awk '$1 ~ /^[0-9]+$/ { size = $3; vma = $4; next } size != "" && /CODE/ { print vma, size } { size = "" }')

# nearest_symbol <address>: sets $fn to the last text symbol at or below the address.
nearest_symbol() {
    local addr=$1 entry inside=
    fn="??"
    for entry in "${code[@]}"; do
        (( ${entry% *} <= addr && addr < ${entry#* } )) && inside=1
    done
    [ -n "$inside" ] || return 0
    for entry in "${symbols[@]}"; do
        (( ${entry%% *} <= addr )) || break
        fn=${entry#* }
    done
}

frame='^[[:space:]]*#([0-9]+) 0x([0-9a-fA-F]{1,8})[[:space:]]*$'
while IFS= read -r line || [ -n "$line" ]; do
    line=${line%$'\r'}
    if [[ ! $line =~ $frame ]]; then
        printf '%s\n' "$line"
        continue
    fi
    index=${BASH_REMATCH[1]}
    addr=$((16#${BASH_REMATCH[2]}))
    (( index == 0 || addr == 0 )) || addr=$((addr - 1))
    fn= place=
    { read -r fn; read -r place; } < <("$ADDR2LINE" -f -e "$elf" "$(printf '0x%x' "$addr")") || true
    if [ -z "$fn" ] || [ "$fn" = "??" ]; then
        nearest_symbol "$addr"
    fi
    place=${place:-??:0}
    printf '#%s %s %s\n' "$index" "$fn" "${place%% (*}"
done < "$log"
