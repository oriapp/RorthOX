#!/usr/bin/env bash
#
# Sleep with every task asleep (syscall 12): the kernel halts in its idle loop with interrupts on
# until a timer tick makes a task due, and IRQs that come in meanwhile return to that loop.
#
# A copy of bin/os.bin gets programs/libtest as shell.elf (and as libtest.elf). The copies the kernel starts on
# consoles 2 to 4 only wait for a key, and console 1's sleeps half a second first so they get there before it
# starts, so it is the only task that runs. With no arguments it times its sleeps with the tick syscall (19)
# and reads no kernel memory. It sleeps 5000 ms alone, then starts
# "libtest.elf idlechild", which sleeps 6000 ms, and sleeps 3000 ms itself (both asleep, different
# deadlines), then sleeps forever. The program reports on the debug log (tap.h) that each sleep
# returned 0 after enough ticks (so the clock kept running while the CPU was halted), that the key
# typed during the first sleep was read after it, and that its registers and stack survived every
# sleep (so a key or an NMI taken in the idle loop didn't touch the sleeper's saved state).
# Meanwhile the VM is stopped a few times and the QEMU monitor shows, every time:
#   - the CPU halted in ring 0 at IRQ_ON_AND_PAUSE + 2 (the cli after sti; hlt), with IF set,
#     CS 0x08, DS 0x10 and the kernel's page directory in CR3;
#   - no IRQ in service at the master PIC (isr=00), so the tick and the keyboard still get through.
# The CPU halts only when no task is runnable, so a halt with a task sleeping is the idle loop.
# During the first sleep a key and an NMI come in (the look afterwards waits until the guest has
# taken them): the CPU must be halted again afterwards and the
# idle stack pointer the same as before; the live bytes of IRQ_ON_AND_PAUSE are sti; hlt; cli; ret
# (fb f4 fa c3).
# A stop can land while the CPU is not halted: in the IRQ stub or handler for a tick or key that
# just ended the halt, in task_next's loop around the halt, or (first look) before the program's
# sleep call. With KVM it can also land halted with a tick in service (isr=01): QEMU has
# acknowledged the tick at the PIC for the halted CPU, but the CPU has not taken it yet. Such a
# sample is kept as busy-<n>.txt and the VM runs on and is sampled again, up to SAMPLE_TRIES
# times. Every look must end in a halted sample, and the checks above (and the stack pointer
# comparisons) use only that one. An IRQ the kernel never acknowledges stays in service in
# every sample.
#
# Env: BOOT_TIMEOUT=60   STEP_TIMEOUT=60   SAMPLE_TRIES=20

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-60}"
SAMPLE_TRIES="${SAMPLE_TRIES:-20}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/kernel-symbols.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/sleep-idle
PROGRAM=programs/libtest/build/libtest.elf
mkdir -p "$OUT"
rm -rf "$OUT"/snap-* "$OUT"/*.txt "$OUT"/*.bin
[ -f bin/os.bin ] && [ -f "$PROGRAM" ] && [ -f build/kernelfull.o ] || { echo "sleep-idle: run 'make all' first" >&2; exit 1; }

echo "sleep-idle: kernel symbols"
# Only the symbols this test reads (no jiffies, task list or struct offsets): the idle loop, the kernel
# directory and the TSS (esp0 is the top of the kernel stack the idle loop runs on).
kernel_link_or_stop "$OUT" sleep-idle IRQ_ON_AND_PAUSE kernel_chunk tss || exit 1
PAUSE_RESUME=$(printf '%08x' $((0x${SYM_PAUSE:-0} + 2)))

hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
cp bin/os.bin "$OUT/idle.bin"
mattrib -i "$OUT/idle.bin" -r ::shell.elf
mcopy -o -i "$OUT/idle.bin" "$PROGRAM" ::shell.elf
mcopy -i "$OUT/idle.bin" "$PROGRAM" ::libtest.elf

R="$OUT/results.txt"
: > "$R"

# word <file> [offset]: the little-endian 32-bit word at offset (hex) in file, as 8 hex digits.
word() { od -An -tx4 -j $((0x${2:-0})) -N4 "$1" | tr -d ' \n'; }

# sample <dir>: stop the VM, save registers, PIC state, the bytes at IRQ_ON_AND_PAUSE, TSS esp0 and the kernel
# page directory in <dir>, then let it run on.
sample() {
    local d="$1" lines
    rm -f "$d"/*.bin "$d/monitor.txt"
    qemu_cmd "stop"
    lines=$(wc -l < "$Q_OUT/monitor.log")
    qemu_cmd "info registers"
    qemu_cmd "info pic"
    qemu_cmd "pmemsave 0x$SYM_KERNEL_CHUNK 4 \"$d/chunk.bin\""
    qemu_cmd "pmemsave 0x$SYM_PAUSE 4 \"$d/pause.bin\""
    qemu_cmd "pmemsave $((0x$SYM_TSS + 4)) 4 \"$d/esp0.bin\""
    wait_file "$d/pause.bin" 4 && wait_file "$d/chunk.bin" 4 && wait_file "$d/esp0.bin" 4 || true
    if [ -f "$d/chunk.bin" ]; then
        qemu_cmd "pmemsave 0x$(word "$d/chunk.bin") 4 \"$d/directory.bin\""
        wait_file "$d/directory.bin" 4 || true
    fi
    tail -n +"$((lines + 1))" "$Q_OUT/monitor.log" | tr -d '\r' > "$d/monitor.txt"
    qemu_cmd "cont"
}

# snap <name>: sample into snap-<name>/ until the CPU is halted (HLT=1) with nothing in service
# at the master PIC (isr=00), at most SAMPLE_TRIES times. Such a sample is final whatever else it
# shows (idle_ok judges it); the only halt the kernel has is IRQ_ON_AND_PAUSE (and PANIC). After
# the last try the sample stays as it is, so idle_ok fails it (not halted, or an IRQ in service).
snap() {
    local name="$1" d="$OUT/snap-$1" try
    rm -rf "$d"
    mkdir -p "$d"
    for ((try = 1; ; try++)); do
        sample "$d"
        grep -q 'HLT=1' "$d/monitor.txt" && grep -qE '^pic0: .* isr=00 ' "$d/monitor.txt" && break
        echo "  $name: sample $try not halted or IRQ in service ($(grep -o 'HLT=[01]' "$d/monitor.txt" | head -n 1) $(grep -oE '(EIP|ESP|EFL)=[0-9a-f]*|CPL=[0-3]' "$d/monitor.txt" |
            head -n 4 | tr '\n' ' ')$(grep -oE '^pic0: .* isr=[0-9a-f]*' "$d/monitor.txt" | grep -o 'isr=[0-9a-f]*'))"
        ((try < SAMPLE_TRIES)) || break
        mv "$d/monitor.txt" "$d/busy-$try.txt"
        sleep 0.1
    done
}

# idle_ok <name>: the CPU in snap-<name> is halted in the idle loop in ring 0 with interrupts on, on the
# kernel's page directory. Writes "PASS <name> idle" or the reasons.
idle_ok() {
    local name="$1" d="$OUT/snap-$1" m bad="" eip efl cr3 dir
    m="$d/monitor.txt"
    eip=$(grep -o 'EIP=[0-9a-f]*' "$m" | head -n 1 | cut -d= -f2)
    efl=$(grep -o 'EFL=[0-9a-f]*' "$m" | head -n 1 | cut -d= -f2)
    cr3=$(grep -o 'CR3=[0-9a-f]*' "$m" | head -n 1 | cut -d= -f2)
    dir=$(word "$d/directory.bin" 2> /dev/null || true)
    echo "  $name: EIP=$eip EFL=$efl CR3=$cr3 (kernel directory $dir) $(grep -o 'ESP=[0-9a-f]*' "$m" | head -n 1)"
    grep -E '^pic[01]: ' "$m" | sed 's/^/    /' || true
    [ "$eip" = "$PAUSE_RESUME" ] || bad="$bad EIP=$eip (want $PAUSE_RESUME)"
    grep -q 'HLT=1' "$m" || bad="$bad not halted"
    grep -q 'CPL=0' "$m" || bad="$bad not ring 0"
    grep -q 'CS =0008' "$m" || bad="$bad CS not 0x08"
    grep -q 'DS =0010' "$m" || bad="$bad DS not 0x10"
    [ -n "$efl" ] && (((0x$efl & 0x200) != 0)) || bad="$bad IF clear"
    [ -n "$cr3" ] && [ -n "$dir" ] && [ "$cr3" = "$dir" ] || bad="$bad CR3 not the kernel directory"
    grep -qE '^pic0: .* isr=00 ' "$m" || bad="$bad master PIC has an IRQ in service"
    if [ -z "$bad" ]; then echo "PASS $name idle" >> "$R"; else echo "  $name:$bad"; fi
}

# esp_of <name>: ESP of a halted sample, empty for any other.
esp_of() {
    local m="$OUT/snap-$1/monitor.txt"
    grep -q 'HLT=1' "$m" && grep -o 'ESP=[0-9a-f]*' "$m" | head -n 1 | cut -d= -f2
}

# depth_of <name>: how far below its kernel stack's top (TSS esp0) the idle loop of a halted sample runs. Each task has
# its own kernel stack, and the idle loop runs on the one of the task that went idle last, so the same loop on
# another task's stack has another ESP and the same depth.
depth_of() {
    local esp
    esp=$(esp_of "$1")
    [ -n "$esp" ] && [ -f "$OUT/snap-$1/esp0.bin" ] && echo $((0x$(word "$OUT/snap-$1/esp0.bin") - 0x$esp))
}

# mon <command>...: run monitor commands and put what they printed in $OUT/mon.txt (a pmemsave after them
# says they are done: the monitor takes commands in order).
mon() {
    local lines c
    lines=$(wc -l < "$Q_OUT/monitor.log")
    rm -f "$OUT/barrier.bin"
    for c in "$@"; do qemu_cmd "$c"; done
    qemu_cmd "pmemsave 0 1 \"$OUT/barrier.bin\""
    wait_file "$OUT/barrier.bin" 1 || return 1
    tail -n +"$((lines + 1))" "$Q_OUT/monitor.log" | tr -d '\r' > "$OUT/mon.txt"
}

# irq1_in <file>: the IRQ 1 count in the output of info irq.
irq1_in() { awk '/isa-i8259/ { on = 1 } on && $1 == "1:" { n = $2 } END { print n + 0 }' "$1"; }

# irq1_count: how often QEMU's keyboard raised IRQ 1 at the PIC so far (info irq, section isa-i8259).
irq1_count() {
    mon "info irq" || return 1
    irq1_in "$OUT/mon.txt"
}

# irqs_taken <count>: wait until the IRQ 1 count has reached <count> and the master PIC has nothing
# pending or in service, so the guest has acknowledged every IRQ 1 raised.
irqs_taken() {
    local i
    for ((i = 0; i < 100; i++)); do
        mon "info irq" "info pic" || return 1
        if [ "$(irq1_in "$OUT/mon.txt")" -ge "$1" ] &&
            grep -qE '^pic0: irr=00 .* isr=00 ' "$OUT/mon.txt"; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

echo "sleep-idle: boot (libtest.elf as shell.elf)"
qemu_start "$OUT/idle.bin" "$OUT"
# The program has no shell: its own markers say where it is. "# ready libtest" comes right before its
# first sleep, alone, "# idle sleeping 2" and "# idlechild sleeping 1" before the two that overlap.
if wait_log '^# ready libtest$' "$BOOT_TIMEOUT"; then
    snap s1
    [ "$(od -An -tx1 "$OUT/snap-s1/pause.bin" | tr -d ' \n')" = fbf4fac3 ] && echo "PASS pause bytes" >> "$R"
    # A key and an NMI while it sleeps. The look comes after the guest has taken them: QEMU's own count of
    # keyboard IRQs (info irq) is up by 2 (press and release) and nothing is pending or in service at the
    # master PIC (an NMI is taken before any IRQ, so it came in first). A look before that could
    # see the halt of s1 again and pass without testing anything.
    base=$(irq1_count)
    qemu_cmd "sendkey k"
    qemu_cmd "nmi"
    irqs_taken $((base + 2)) && echo "PASS key and NMI taken" >> "$R"
    snap s2
    idle_ok s1
    idle_ok s2
    [ -n "$(esp_of s1)" ] && [ "$(esp_of s1)" = "$(esp_of s2)" ] && echo "PASS idle stack" >> "$R"
fi
if wait_log '^# idle sleeping 2$' "$STEP_TIMEOUT" && wait_log '^# idlechild sleeping 1$' "$STEP_TIMEOUT"; then
    snap s3
    idle_ok s3
    [ -n "$(depth_of s1)" ] && [ "$(depth_of s1)" = "$(depth_of s3)" ] && echo "PASS idle stack again" >> "$R"
fi
# The child ends while the parent sleeps on: idle again, entered from the exit.
if wait_log '^# end .*/libtest[.]elf$' "$STEP_TIMEOUT"; then
    snap s4
    idle_ok s4
fi
echo "ended=$(log_count '^# end ')" > "$OUT/ended.txt"
qemu_stop || true
[ "$hash_before" = "$(sha256sum bin/os.bin | cut -d' ' -f1)" ] && echo "unchanged" > "$OUT/image.txt" ||
    echo "changed" > "$OUT/image.txt"

check "IRQ_ON_AND_PAUSE and kernel_chunk found in the kernel"  "$OUT/symbols.txt" "found" line
check "no kernel panic (debug log)"                           "$Q_LOG" "$Q_PANIC" absent
check "IRQ_ON_AND_PAUSE is sti; hlt; cli; ret"                "$R" "PASS pause bytes" line
check "alone asleep: halted in the idle loop, kernel CR3"     "$R" "PASS s1 idle" line
check "the guest took the key IRQs and the NMI"              "$R" "PASS key and NMI taken" line
check "after a key and an NMI: still halted in the idle loop" "$R" "PASS s2 idle" line
check "idle stack pointer unchanged over the key and NMI"     "$R" "PASS idle stack" line
check "two tasks asleep: halted in the idle loop"             "$R" "PASS s3 idle" line
check "idle stack depth the same in the second sleep"            "$R" "PASS idle stack again" line
check "child ended, parent asleep: halted in the idle loop"   "$R" "PASS s4 idle" line
tap_check "every sleep returned 0 after enough ticks, the key was read, registers kept" "$Q_LOG"
check "only the child ended (the parent sleeps on)"           "$OUT/ended.txt" "ended=1" line
check_that "the child exited with status 0" test "$(program_status libtest.elf)" = 0
check "bin/os.bin not changed by the test"                    "$OUT/image.txt" "unchanged" line
finish sleep-idle
