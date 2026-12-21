#!/usr/bin/env bash
#
# Process memory isolation: ring 3 reaches only its own pages.
#
# Host part: scripts/tests/host/page-tables.c runs the real paging.c (and process_malloc/
# process_free on top of it): default identity maps are present, writable and supervisor-only with
# page zero absent (PTE 0 is 0, PDE 0 present), nothing maps virtual 0 present again, a
# user page opens its PDE and no neighbour, free restores a supervisor identity page, a failed
# malloc leaves no user page, the loaded directory is never changed, constructor failures unwind.
# Mappings are all or nothing: a leaf under a missing or 4 MiB PDE (any value), a range touching
# such a PDE anywhere, a NULL or loaded directory, a wrapping range, a negative count or flags
# above bit 11 are refused with no PDE or PTE changed, and a page whose revocation is refused stays
# owned and allocated. Task directories share the kernel's page tables and copy only the ones they
# write; the kernel's tables never change.
#
# QEMU part: fault.elf (programs/faulttest) runs as a probe: it checks that its own data, stack,
# allocation and code work (a TAP result), writes its mailbox ("# box <tag> 0x..."), then
# "# ready probe <tag>" and waits. scripts/tests/lib/isolation.py finds the probe's process by that
# mailbox, writes an operation and a target address into it and follows what the CPU and the kernel
# do: a user #PF on exactly the probe's instruction, error 0x5 (read or call) or 0x7 (write), CR2 =
# target, from ring 3, in the probe's task and directory, the probe's whole map as the CPU sees it
# ("info mem": only its stack, ELF segments and live allocations are user pages, and nothing is
# mapped below 0x1000), interrupt_handler's frame, process_terminate on the probe's process under
# the kernel directory (no user page at all, page zero absent too), then the probe's slot and task
# gone. The log shows the same from the outside: one "# fault 14" line, then the probe's "# end",
# and no "not ok" ("survived": the access was let through).
#   k*: kernel text (call), kernel data, heap table (read, write), VGA, boot stack, TSS entry stack
#       (read, write), 0x7fff000 and 0xfffff000 (PDEs with no user page), the pages around the
#       user stack and after the program (PDEs with user pages: the neighbours stay supervisor)
#   p*: the probe's own page directory and task, the shell's page directory, the heap pages
#       behind the probe's read-only code (read, write) and its stack, a write to its own
#       read-only code page, and a page it freed that the kernel now uses (kernel data, e.g. a child's
#       process or task structures or page tables)
#   f*: "fault.elf owner" keeps a page with a known pattern live, right next to the probe's own
#       pages (same PDE), while its probe reads it, writes it, and hands it to print, write, read
#       and stat (each must return -EFAULT: four TAP results); the owner then finds its page
#       unchanged (its own TAP result). The write opens (creates) ISO.TXT before its refused write:
#       afterwards mtools shows it empty and fsck.fat finds nothing on the image
#       (scripts/tests/lib/legacy-fat-image.py labelled).
# After each boot's attacks blank.elf runs from the same shell (status 0) and the kernel heap is
# back where it was, the shell's command nodes included. A boot's remaining attacks are skipped
# only when a probe never armed or its debugger session broke.
#
# Needs python3, cc and i686-elf-ld.  Env: HOST_ONLY=1 (host part only), BOOT_TIMEOUT=60,
# STEP_TIMEOUT=20, ISOLATION_BOOTS="kernel process foreign"

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-20}"
BOOTS="${ISOLATION_BOOTS:-kernel process foreign}"
. ./scripts/qemu-lib.sh
# The legacy image is only the disk (legacy-fat-image.py says why): start bin/kernel.bin through Multiboot.
Q_KERNEL=bin/kernel.bin
. ./scripts/tests/lib/fsck-fat.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/isolation
PROGRAM=programs/faulttest/build/faulttest.elf
rm -rf "$OUT"
mkdir -p "$OUT"

# --- host part -----------------------------------------------------------------------------------
host_failed=0
if "${HOST_CC:-cc}" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -rdynamic -w -Wl,--wrap=kzalloc \
    -I kernel -I build/config -I scripts/tests/host scripts/tests/host/page-tables.c scripts/tests/host/kalloc.c \
    kernel/memory/paging/paging.c kernel/task/process.c kernel/string/string.c kernel/memory/memory.c \
    -o "$OUT/page-tables" > "$OUT/page-tables-build.log" 2>&1; then
    "$OUT/page-tables" > "$OUT/page-tables.log" 2>&1 || host_failed=1
    cat "$OUT/page-tables.log"
else
    cat "$OUT/page-tables-build.log"
    host_failed=1
fi
echo "host=$host_failed" > "$OUT/host.txt"
check "host: real page tables, process_malloc and process_free" "$OUT/host.txt" "host=0" line
if [ "${HOST_ONLY:-0}" != 0 ]; then
    Q_OUT=$OUT   # no QEMU screen in this run; finish prints "(none)"
    finish isolation
    exit 0
fi

# --- QEMU part -----------------------------------------------------------------------------------
command -v python3 > /dev/null || { echo "isolation: python3 not found" >&2; exit 1; }
[ -f "$PROGRAM" ] || { echo "isolation: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
i686-elf-ld -L build/config -T kernel/linker.ld --oformat elf32-i386 build/kernelfull.o -o "$OUT/kernel.elf"
i686-elf-objcopy -O binary "$OUT/kernel.elf" "$OUT/kernel-relinked.bin"
cmp -s "$OUT/kernel-relinked.bin" bin/kernel.bin && echo same > "$OUT/relink.txt" || echo differs > "$OUT/relink.txt"
check "relinked kernel ELF is bin/kernel.bin byte for byte" "$OUT/relink.txt" "same" line

# Struct offsets, compiled with the kernel's own headers (an array of offset + 1 bytes each).
cat > "$OUT/offsets.c" << 'EOF'
#include "task/task.h"
#include "task/process.h"
char off_task_next[offsetof(struct task, next) + 1];
char off_task_process[offsetof(struct task, process) + 1];
char off_task_page_directory[offsetof(struct task, page_directory) + 1];
char off_process_allocations[offsetof(struct process, allocations) + 1];
char off_process_filename[offsetof(struct process, filename) + 1];
char off_allocation_size[sizeof(struct process_allocation) + 1];
char off_max_allocations[RORTHOX_MAX_PROGRAM_ALLOCATIONS + 1];
EOF
i686-elf-gcc -std=gnu99 -ffreestanding -fno-common -I kernel -I build/config -c "$OUT/offsets.c" -o "$OUT/offsets.o"
i686-elf-nm -S "$OUT/offsets.o" | while read -r _ size _ name; do echo "${name#off_} $((0x$size - 1))"; done > "$OUT/offsets.txt"
[ "$(wc -l < "$OUT/offsets.txt")" -eq 7 ] || { echo "isolation: struct offsets missing" >&2; cat "$OUT/offsets.txt"; exit 1; }

# A "ret" in the kernel's text: calling it from ring 3 must fault on the fetch (on a kernel that
# let ring 3 run it, it would just return).
KTEXT=$(i686-elf-objdump -d "$OUT/kernel.elf" |
    awk '/^[0-9a-f]+ <paging_is_aligned>:/ { f = 1 } f && /\tret/ && !done { sub(":", "", $1); print "0x" $1; done = 1 }')
KDATA=$(grep -E '^\s+0x[0-9a-f]+\s+current_task$' build/kernel.map | awk '{ print $1 }' | head -n 1)
echo "  kernel text ret at $KTEXT, current_task at $KDATA"
[ -n "$KTEXT" ] && [ -n "$KDATA" ] || { echo "isolation: kernel addresses missing" >&2; exit 1; }

config_value() {
    awk -v key="$1" '$1 == "#define" && $2 == key { print $3 }' kernel/config.h
}
table_address=$(config_value RORTHOX_HEAP_TABLE_ADDRESS)
table_bytes=$(( $(config_value RORTHOX_HEAP_SIZE_BYTES) / $(config_value RORTHOX_HEAP_BLOCK_SIZE) ))

# free_blocks: number of free heap blocks, read twice with the guest stopped until two reads agree.
free_blocks() {
    local i n last=
    for ((i = 0; i < 20; i++)); do
        rm -f "$Q_OUT/heap.bin"
        qemu_cmd "stop"
        qemu_cmd "pmemsave $table_address $table_bytes \"$Q_OUT/heap.bin\""
        qemu_cmd "cont"
        wait_file "$Q_OUT/heap.bin" "$table_bytes" || return 1
        n=$(LC_ALL=C tr -d '\001-\377' < "$Q_OUT/heap.bin" | wc -c)
        [ "$n" = "$last" ] && { echo "$n"; return 0; }
        last=$n
        sleep 0.3
    done
    return 1
}

# wait_heap <free blocks> : the kernel heap settles at that many free blocks (programs ending).
wait_heap() {
    local deadline=$((SECONDS + STEP_TIMEOUT)) n=
    while ((SECONDS < deadline)); do
        n=$(free_blocks) || n=
        [ "$n" = "$1" ] && break
        sleep 0.5
    done
    echo "${n:-?}"
}

# note_value <what> <tag>: the hex value of the last "# <what> <tag> 0x..." note in the log.
note_value() {
    awk -v what="$1" -v tag="$2" '$1 == "#" && $2 == what && $3 == tag && $4 ~ /^0x[0-9a-f]+$/ { v = $4 } END { print v }' "$Q_LOG"
}

# wait_note <what> <tag> <seconds>: that note is in the log.
wait_note() {
    wait_log "^# $1 $2 0x[0-9a-f]+\$" "$3"
}

IMAGE="$OUT/isolation.bin"
image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
python3 -B scripts/tests/lib/legacy-fat-image.py labelled "$IMAGE" > "$OUT/legacy.txt"
mcopy -i "$IMAGE" "$PROGRAM" ::fault.elf
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
trap 'rm -rf "$GDB_DIR"' EXIT
SOCK="$GDB_DIR/gdb"

# attack <tag> <mode> <op> <target> [options]: launch "fault.elf <mode> <tag>" and run one attack.
attack() {
    local tag="$1" mode="$2" op="$3" target="$4" box owner_done= ids id status wanted fault_lines probe_status
    shift 4
    local opts=("$@")
    echo "isolation: $tag ($mode, $op $target)"
    STOP=1
    start_program "fault.elf $mode $tag"
    if [ "$mode" = owner ]; then
        wait_note done "$tag" "$STEP_TIMEOUT" && wait_note sentinel "$tag" "$STEP_TIMEOUT" || return 0
        owner_done=$(note_value done "$tag")
        target=$(note_value sentinel "$tag")
        opts+=("done=$owner_done")
    fi
    wait_log "^# ready probe $tag\$" "$STEP_TIMEOUT" || return 0
    box=$(note_value box "$tag")
    [ -n "$box" ] || return 0
    if python3 -B scripts/tests/lib/isolation.py attack "$SOCK" build/kernel.map "$OUT/kernel.elf" "$OUT/offsets.txt" \
        "$PROGRAM" "$D/$tag.txt" "$tag" "$op" "$target" "box=$box" "${opts[@]}" > "$D/$tag.log" 2>&1; then
        status=0
    else
        status=$?
    fi
    sed 's/^/  /' "$D/$tag.log"
    echo "exit=$status" > "$D/$tag-status.txt"
    check "$tag: debugger session finished without errors" "$D/$tag-status.txt" "exit=0" line
    # Both processes of an owner or reuse run end: the probe (killed by the fault, or ending normally
    # for "s"), then the owner (it finds its page unchanged once the debugger wrote "done") or the
    # child the probe started (once it gets a key). The probe's lines end at its first "# end".
    if [ "$mode" = reuse ]; then
        qemu_cmd "sendkey k"
    fi
    wanted=1
    [ "$mode" = probe ] || wanted=2
    if ! wait_log "$Q_END_ERE" "$STEP_TIMEOUT" $((Q_ENDS + wanted)); then
        check_failed "$tag: $wanted processes ended ($(($(log_count "$Q_END_ERE") - Q_ENDS)) did)"
        return 0
    fi
    tail -n +$((Q_START + 1)) "$Q_LOG" > "$D/$tag-run.log"
    : > "$D/$tag-probe.log"
    : > "$D/$tag-second.log"
    awk -v d="$D/$tag" '{ print > (ends ? d "-second.log" : d "-probe.log") } /^# end / { ends++ }' "$D/$tag-run.log"
    # The probe seen from outside: own memory worked and (for "s") the four syscalls refused, a plan
    # that matches, no "not ok" ("survived" would be one); for r/w/x one "# fault 14" before its "# end"
    # and no exit status, for "s" a normal exit with status 0.
    tap_check "$tag: own data, stack, allocation and code work; nothing the probe did was let through" "$D/$tag-probe.log"
    fault_lines=$(grep -acE '^# fault ' "$D/$tag-probe.log" || true)
    probe_status=$(program_status fault.elf "$D/$tag-probe.log") || probe_status=
    if [ "$op" = s ]; then
        check_that "$tag: the probe ended normally (status 0, no fault)" test "$fault_lines" = 0 -a "$probe_status" = 0
    else
        check_that "$tag: one \"# fault 14\", and the probe never reached its exit" test \
            "$fault_lines" = 1 -a "$(grep -acE '^# fault 14 ' "$D/$tag-probe.log" || true)" = 1 -a -z "$probe_status"
    fi
    if [ "$op" = s ]; then
        ids="probe_found target_pte target_pde no_exception kernel_map slot_cleared"
    else
        ids=$FAULT_IDS
    fi
    case " ${opts[*]} " in *" owner=1 "*) ids="$ids owner_live owner_unchanged" ;; esac
    case " ${opts[*]} " in *" freed=1 "*) ids="$ids freed_reused" ;; esac
    for id in $ids; do
        check "$tag: $id" "$D/$tag.txt" "PASS ${tag}_$id" line
    done
    if [ "$mode" = owner ]; then
        tap_check "$tag: the owner's page is unchanged (its own check)" "$D/$tag-second.log"
    elif [ "$mode" = reuse ]; then
        tap_check "$tag: the child that reused the page ran and finished" "$D/$tag-second.log"
    fi
    [ "$status" = 0 ] && STOP=0
    return 0
}

FAULT_IDS="probe_found target_pte target_pde stub_vector error_code cr2 cpl3 faulting_task instruction user_map handler_frame terminated kernel_map slot_cleared"

run_boot() {
    local name="$1" before= after= want
    D="$OUT/$name"
    mkdir -p "$D"
    STOP=1
    KEPT=0   # blocks kept for good: none, the user library frees the shell's command nodes
    echo "isolation: boot $name"
    rm -f "$SOCK"
    QEMU_FLAGS="-gdb unix:$SOCK,server=on,wait=off" qemu_start "$IMAGE" "$D"
    trap 'qemu_kill; rm -rf "$GDB_DIR"' EXIT
    if wait_shell "$BOOT_TIMEOUT" && before=$(free_blocks); then
        STOP=0
        case "$name" in
            kernel)
                attack k1 probe x "$KTEXT" pde_u=1
                ((STOP)) || attack k2 probe r "$KDATA" pde_u=1
                ((STOP)) || attack k3 probe r 0x7e00 pde_u=1
                ((STOP)) || attack k4 probe w 0x7e00 pde_u=1
                ((STOP)) || attack k5 probe r 0xb8000 pde_u=1
                ((STOP)) || attack k6 probe r 0x1ff000 pde_u=1
                ((STOP)) || attack k7 probe r 0x5ff000 pde_u=1
                ((STOP)) || attack k8 probe w 0x5ff000 pde_u=1
                ((STOP)) || attack k9 probe r 0x7fff000 pde_u=0
                ((STOP)) || attack k10 probe r 0xfffff000 pde_u=0
                ((STOP)) || attack k11 probe r 0x3fa000 pde_u=1
                ((STOP)) || attack k12 probe r 0x3ff000 pde_u=1
                ((STOP)) || attack k13 probe r afterprog pde_u=1
                ;;
            process)
                attack p1 probe r owndir
                ((STOP)) || attack p2 probe r owntask
                ((STOP)) || attack p3 probe r shelldir
                ((STOP)) || attack p4 probe r elfalias
                ((STOP)) || attack p5 probe w elfalias
                ((STOP)) || attack p6 probe r stackalias
                ((STOP)) || attack p7 probe w 0x400000 pte=user-ro pde_u=1
                ((STOP)) || attack p8 reuse r freed freed=1
                ;;
            foreign)
                attack f1 owner r sentinel owner=1 pde_u=1
                ((STOP)) || attack f2 owner w sentinel owner=1 pde_u=1
                ((STOP)) || attack f3 owner s sentinel owner=1 pde_u=1
                ;;
        esac
        if ((STOP == 0)); then
            # The shell is still the shell: it starts a program, which ends with status 0.
            run_program "blank.elf" "$STEP_TIMEOUT" || true
            want=$((before - KEPT))
            after=$(wait_heap "$want")
        fi
    fi
    qemu_stop || true
    { [ -n "$before" ] && [ -n "$after" ] && echo "heap kept=$((before - after))"; } > "$D/state.txt" || true
    echo "  free blocks before ${before:-?}, after ${after:-?} ($KEPT may be kept)"
    ((STOP == 0)) && echo "all attacks" > "$D/ran.txt" || echo "stopped" > "$D/ran.txt"
    check "$name: all attacks ran to the end"                    "$D/ran.txt" "all attacks" line
    check_that "$name: blank.elf ran from the shell afterwards (status 0)" test "${Q_STATUS:-}" = 0
    check "$name: kernel heap back where it was"                 "$D/state.txt" "heap kept=$KEPT" line
    check "$name: no kernel panic (debug log)"                   "$Q_LOG" "$Q_PANIC" absent
}

for b in $BOOTS; do
    run_boot "$b"
done
rm -rf "$GDB_DIR"

# The disk after the boots: the foreign boot's refused write left an empty ISO.TXT, nothing else.
if [[ " $BOOTS " == *" foreign "* ]]; then
    mdir -i "$IMAGE" :: > "$OUT/mdir.txt" 2>&1 || true
    awk '$1 == "ISO" && $2 == "TXT" { print "ISO.TXT size " $3 }' "$OUT/mdir.txt" > "$OUT/iso-txt.txt"
    check "foreign: ISO.TXT created and empty (the write was refused)" "$OUT/iso-txt.txt" "ISO.TXT size 0" line
fi
fsck_clean "fsck.fat: the image is clean after the boots" "$IMAGE" 61029 "$OUT/fsck.log"

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish isolation
