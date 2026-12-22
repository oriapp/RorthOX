# Kernel addresses and struct offsets for the debugger-side tests. Source it after qemu-lib.sh,
# then call kernel_symbols <outdir>. Sets (hex, without 0x):
#   SYM_TICKS          the PIT tick counter (jiffies, static in pit.c)
#   SYM_CURRENT_TASK   current_task
#   SYM_TASK_HEAD      task_head, the first task in the task list
#   SYM_PAUSE          IRQ_ON_AND_PAUSE
#   SYM_TASK_NEXT      task_next
#   SYM_TSS            tss, the TSS (esp0 at offset 4 is the top of the running task's kernel stack)
#   SYM_KERNEL_CHUNK   kernel_chunk (static in kernel.c), the kernel's page directory
#   SYM_HEAP_TABLE     kernel_heap_table, the kernel heap's table: a pointer to the entries, then their number
#   SYM_TASK_TAIL, SYM_CURRENT_PROCESS (keyboard_owners: its first entry is console 1's keyboard owner), SYM_PROCESSES (static in process.c,
#   the process slots), SYM_ISR80H_HANDLER
#   TASK_WAIT_KEY      the value of TASK_WAIT_KEY (the state of a task that waits for a key, syscall 33)
#   TASK_REGISTERS_OFFSET, TASK_STATE_OFFSET, TASK_WAKE_OFFSET, TASK_NEXT_OFFSET,
#   TASK_PROCESS_OFFSET, TASK_DIRECTORY_OFFSET, TASK_PREV_OFFSET, TASK_ID_OFFSET, TASK_KERNEL_ESP_OFFSET   offsets in struct task
#   PROCESS_FILENAME_OFFSET, PROCESS_ID_OFFSET, PROCESS_TASK_OFFSET  offsets in struct process
#   WAIT_QUEUE_HEAD_OFFSET  offset of head (the first waiter) in struct wait_queue
#   FRAME_CS_OFFSET    offset of cs in struct interrupt_frame
#   MAX_PROCESSES      the number of process slots
#   CONSOLES           the number of consoles, each with its shell from boot
# Statics are not in build/kernel.map, so the kernel objects are linked once more as an ELF.
# That link uses ld directly while bin/kernel.bin is linked through gcc, so the result is checked
# against the real link: every global named in build/kernel.map must have the same address in the
# ELF, and the ELF's loaded bytes must be bin/kernel.bin byte for byte (this covers the statics).
# Returns 1 if something is missing (a cross tool, a symbol or the struct fields) or the check fails;
# a missing cross tool is named in an error message.
#
# kernel_link_symbols <outdir> [<name>...] does the link and the check only and sets the SYM_*
# addresses: a test that reads just a few of them (sleep-idle: IRQ_ON_AND_PAUSE and kernel_chunk)
# needs nothing else to exist. Every <name> given (statics too) must be in the relinked kernel and,
# if the map has it, at the same address (on top of the check of every global in the map).
# Returns 0 if the link is sound, 1 if a check failed, 2 if a cross tool or the link is missing.
#
# Only the host uses these: sleep.sh, sleep-idle.sh and guest-state.sh read jiffies, the task list
# and struct task through the QEMU monitor and gdbstub while the VM is stopped. The user programs
# they run get no
# kernel address and never read kernel memory (they time themselves with the tick syscall).
kernel_link_symbols() {
    local out="$1" elf="$1/kernel.elf" map=build/kernel.map linked=ok
    shift
    SYM_TICKS='' SYM_CURRENT_TASK='' SYM_TASK_HEAD='' SYM_PAUSE='' SYM_KERNEL_CHUNK='' SYM_HEAP_TABLE=''
    SYM_TASK_TAIL='' SYM_CURRENT_PROCESS='' SYM_PROCESSES='' SYM_ISR80H_HANDLER='' SYM_TASK_NEXT='' SYM_TSS=''
    local tool
    for tool in i686-elf-ld i686-elf-nm i686-elf-objcopy i686-elf-gcc; do
        command -v "$tool" > /dev/null ||
            { echo "  ERROR: $tool not found in PATH: the kernel symbols need the cross toolchain" >&2; return 2; }
    done
    i686-elf-ld -L build/config -T kernel/arch/i686/linker.ld --oformat elf32-i386 build/kernelfull.o -o "$elf" ||
        { echo "  ERROR: i686-elf-ld could not link build/kernelfull.o for the kernel symbols" >&2; return 2; }
    i686-elf-nm "$elf" > "$out/kernel-nm.txt"
    sym() { awk -v n="$1" '$3 == n { print $1; exit }' "$out/kernel-nm.txt"; }
    SYM_TICKS=$(sym jiffies)
    SYM_CURRENT_TASK=$(sym current_task)
    SYM_TASK_HEAD=$(sym task_head)
    SYM_PAUSE=$(sym IRQ_ON_AND_PAUSE)
    SYM_KERNEL_CHUNK=$(sym kernel_chunk)
    SYM_HEAP_TABLE=$(sym kernel_heap_table)
    SYM_TASK_TAIL=$(sym task_tail)
    SYM_CURRENT_PROCESS=$(sym keyboard_owners)
    SYM_PROCESSES=$(sym processes)
    SYM_ISR80H_HANDLER=$(sym isr80h_handler)
    SYM_TASK_NEXT=$(sym task_next)
    SYM_TSS=$(sym tss)
    echo "  jiffies $SYM_TICKS, current_task $SYM_CURRENT_TASK, task_head $SYM_TASK_HEAD, IRQ_ON_AND_PAUSE $SYM_PAUSE, kernel_chunk $SYM_KERNEL_CHUNK"

    # Cross-check with the real link. Map lines "0x<address> <name>" are the global symbols;
    # addresses are compared as numbers (leading zeros dropped).
    if [ -f "$map" ]; then
        awk 'function num(a) { sub(/^0x/, "", a); sub(/^0+/, "", a); return a == "" ? "0" : a }
             NR == FNR { if (NF == 3) nm[$3] = num($1); next }
             NF == 2 && $1 ~ /^0x[0-9a-fA-F]+$/ && $2 ~ /^[A-Za-z_][A-Za-z0-9_.]*$/ {
                 if (!($2 in nm))             print "missing " $2 " (map " $1 ")"
                 else if (nm[$2] != num($1)) print "mismatch " $2 " (map " $1 ", relinked " nm[$2] ")"
                 else                         print "ok " $2
             }' "$out/kernel-nm.txt" "$map" > "$out/map-check.txt"
        local checked bad
        checked=$(grep -c '^ok ' "$out/map-check.txt" || true)
        bad=$(grep -v '^ok ' "$out/map-check.txt" || true)
        if [ -n "$bad" ]; then
            echo "  ERROR: the relinked kernel does not match $map:"
            echo "$bad" | head -n 10 | sed 's/^/    /'
            linked=bad
        fi
        # A name asked for must be in the relinked kernel (statics too) and, if the map has it, at the same address.
        for s in "$@"; do
            if ! awk -v n="$s" '$3 == n { found = 1 } END { exit !found }' "$out/kernel-nm.txt"; then
                echo "  ERROR: $s is not in the relinked kernel"; linked=bad
            elif grep -qE "^(missing|mismatch) $s " "$out/map-check.txt"; then
                echo "  ERROR: $s is not at the same address in $map and the relinked kernel"; linked=bad
            fi
        done
        echo "  $checked globals from $map match the relinked kernel"
    else
        echo "  ERROR: $map not found, can't check the relinked kernel"; linked=bad
    fi
    if i686-elf-objcopy -O binary "$elf" "$out/kernel-relinked.bin" &&
            cmp -s "$out/kernel-relinked.bin" bin/kernel.bin; then
        echo "  relinked kernel image is identical to bin/kernel.bin"
    else
        echo "  ERROR: the relinked kernel image differs from bin/kernel.bin"; linked=bad
    fi

    [ "$linked" = ok ]
}

kernel_symbols() {
    local out="$1" fix="$1/task-offsets" linked=ok rc=0
    TASK_REGISTERS_OFFSET='' TASK_STATE_OFFSET='' TASK_WAKE_OFFSET='' TASK_NEXT_OFFSET=''
    TASK_PROCESS_OFFSET='' TASK_DIRECTORY_OFFSET='' PROCESS_FILENAME_OFFSET=''
    TASK_PREV_OFFSET='' TASK_ID_OFFSET='' PROCESS_ID_OFFSET='' PROCESS_TASK_OFFSET='' FRAME_CS_OFFSET=''
    MAX_PROCESSES='' CONSOLES='' TASK_WAIT_KEY='' TASK_KERNEL_ESP_OFFSET='' WAIT_QUEUE_HEAD_OFFSET=''
    kernel_link_symbols "$out" current_task task_head task_tail keyboard_owners isr80h_handler IRQ_ON_AND_PAUSE task_next ||
        rc=$?
    [ "$rc" -ne 2 ] || return 1
    [ "$rc" -eq 0 ] || linked=bad
    # The offsets as the sizes of arrays, compiled with the kernel's own headers.
    cat > "$fix.c" << 'EOF'
#include "task/task.h"
#include "task/process.h"
#include <asm/frame.h>
char task_registers_offset[offsetof(struct task, registers) + 1];
char task_state_offset[offsetof(struct task, state) + 1];
char task_wake_offset[offsetof(struct task, wake_tick) + 1];
char task_next_offset[offsetof(struct task, next) + 1];
char task_process_offset[offsetof(struct task, process) + 1];
char task_directory_offset[offsetof(struct task, page_directory) + 1];
char process_filename_offset[offsetof(struct process, filename) + 1];
char task_prev_offset[offsetof(struct task, prev) + 1];
char task_id_offset[offsetof(struct task, id) + 1];
char task_kernel_esp_offset[offsetof(struct task, kernel_esp) + 1];
char process_id_offset[offsetof(struct process, id) + 1];
char process_task_offset[offsetof(struct process, task) + 1];
char wait_queue_head_offset[offsetof(struct wait_queue, head) + 1];
char frame_cs_offset[offsetof(struct interrupt_frame, cs) + 1];
char max_processes[RORTHOX_MAX_PROCESSES + 1];
char consoles[RORTHOX_CONSOLES + 1];
char task_wait_key[TASK_WAIT_KEY + 1];
EOF
    if i686-elf-gcc -std=gnu99 -ffreestanding -fno-common -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I include -I include -I build/config -c "$fix.c" -o "$fix.o" \
            > "$fix.log" 2>&1; then
        off() { printf '%x' $((0x$(i686-elf-nm -S "$fix.o" | awk -v n="$1" '$4 == n { print $2 }') - 1)); }
        TASK_REGISTERS_OFFSET=$(off task_registers_offset)
        TASK_STATE_OFFSET=$(off task_state_offset)
        TASK_WAKE_OFFSET=$(off task_wake_offset)
        TASK_NEXT_OFFSET=$(off task_next_offset)
        TASK_PROCESS_OFFSET=$(off task_process_offset)
        TASK_DIRECTORY_OFFSET=$(off task_directory_offset)
        PROCESS_FILENAME_OFFSET=$(off process_filename_offset)
        TASK_PREV_OFFSET=$(off task_prev_offset)
        TASK_ID_OFFSET=$(off task_id_offset)
        TASK_KERNEL_ESP_OFFSET=$(off task_kernel_esp_offset)
        PROCESS_ID_OFFSET=$(off process_id_offset)
        PROCESS_TASK_OFFSET=$(off process_task_offset)
        WAIT_QUEUE_HEAD_OFFSET=$(off wait_queue_head_offset)
        FRAME_CS_OFFSET=$(off frame_cs_offset)
        MAX_PROCESSES=$(off max_processes)
        CONSOLES=$(off consoles)
        TASK_WAIT_KEY=$(off task_wait_key)
    else
        echo "  struct task offsets: the fixture does not compile, see $fix.log"
    fi
    echo "  struct task: registers at $TASK_REGISTERS_OFFSET, state at $TASK_STATE_OFFSET, wake_tick at $TASK_WAKE_OFFSET," \
        "next at $TASK_NEXT_OFFSET, process at $TASK_PROCESS_OFFSET, page_directory at $TASK_DIRECTORY_OFFSET;" \
        "struct process: filename at $PROCESS_FILENAME_OFFSET"
    echo "  task_tail $SYM_TASK_TAIL, keyboard_owners $SYM_CURRENT_PROCESS, processes $SYM_PROCESSES" \
        "($MAX_PROCESSES slots, $CONSOLES consoles), isr80h_handler $SYM_ISR80H_HANDLER; struct task: prev at $TASK_PREV_OFFSET," \
        "id at $TASK_ID_OFFSET; struct process: id at $PROCESS_ID_OFFSET, task at $PROCESS_TASK_OFFSET;" \
        "struct interrupt_frame: cs at $FRAME_CS_OFFSET"
    [ "$linked" = ok ] &&
        [ -n "$SYM_TICKS" ] && [ -n "$SYM_CURRENT_TASK" ] && [ -n "$SYM_TASK_HEAD" ] && [ -n "$SYM_PAUSE" ] &&
        [ -n "$SYM_KERNEL_CHUNK" ] && [ -n "$SYM_HEAP_TABLE" ] && [ -n "$TASK_STATE_OFFSET" ] && [ -n "$TASK_WAKE_OFFSET" ] &&
        [ -n "$TASK_REGISTERS_OFFSET" ] && [ -n "$TASK_NEXT_OFFSET" ] && [ -n "$TASK_PROCESS_OFFSET" ] &&
        [ -n "$TASK_DIRECTORY_OFFSET" ] && [ -n "$PROCESS_FILENAME_OFFSET" ] &&
        [ -n "$SYM_TASK_TAIL" ] && [ -n "$SYM_CURRENT_PROCESS" ] && [ -n "$SYM_PROCESSES" ] &&
        [ -n "$SYM_ISR80H_HANDLER" ] && [ -n "$TASK_PREV_OFFSET" ] && [ -n "$TASK_ID_OFFSET" ] &&
        [ -n "$PROCESS_ID_OFFSET" ] && [ -n "$PROCESS_TASK_OFFSET" ] && [ -n "$FRAME_CS_OFFSET" ] &&
        [ -n "$MAX_PROCESSES" ] && [ -n "$CONSOLES" ] && [ -n "$TASK_WAIT_KEY" ] && [ -n "$SYM_TASK_NEXT" ] && [ -n "$TASK_KERNEL_ESP_OFFSET" ] &&
        [ -n "$WAIT_QUEUE_HEAD_OFFSET" ] && return 0
    echo "  ERROR: kernel symbols or struct offsets missing, or the relinked kernel does not match (see above)" >&2
    return 1
}

# kernel_symbols_or_stop <outdir> <test>: kernel_symbols, then <outdir>/symbols.txt "found" or
# "missing". Missing symbols are a setup failure: say so and return 1, so the caller stops before it
# starts QEMU (a debugger given blank addresses would fail later with misleading checks).
kernel_symbols_or_stop() {
    if kernel_symbols "$1"; then
        echo "found" > "$1/symbols.txt"
        return 0
    fi
    echo "missing" > "$1/symbols.txt"
    echo "$2: setup failed: no kernel symbols for the debugger, QEMU not started" >&2
    return 1
}

# kernel_link_or_stop <outdir> <test> [<name>...]: kernel_link_symbols only (the SYM_* addresses, no
# struct offsets), then <outdir>/symbols.txt "found" or "missing", like kernel_symbols_or_stop. For a test that
# reads just a few symbols, so that a rename of one it doesn't use cannot stop it at setup.
kernel_link_or_stop() {
    local out="$1" test="$2"
    shift 2
    if kernel_link_symbols "$out" "$@"; then
        echo "found" > "$out/symbols.txt"
        return 0
    fi
    echo "missing" > "$out/symbols.txt"
    echo "$test: setup failed: no kernel symbols for the debugger, QEMU not started" >&2
    return 1
}
