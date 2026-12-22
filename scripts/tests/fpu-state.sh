#!/usr/bin/env bash
#
# Every program has its own x87 and SSE registers: the kernel saves them (FXSAVE) when it switches
# to another program and loads them back (FXRSTOR) when the program runs again, a new program starts
# with clean ones, and an unmasked x87 error ends the program (#MF). programs/fputest goes into
# copies of bin/os.bin only and reports on the debug log (tap.h): "ok <n> <name>" per result, "# ready
# <name>" where it waits for a key. Programs run alongside each other, so their result lines
# interleave and the test reads them by name. QEMU monitor samples ("stop", "info registers", "cont")
# show the CPU's registers from outside.
#
#   host  scripts/tests/host/fpu-owner.c: the real kernel/task/task.c with a stand-in FPU that keeps a
#         ledger of every save and restore. It checks which task's state is in the CPU (the owner)
#         after a first launch, a return to the same task, A -> B -> A, a sleeping owner and the
#         idle halt, the owner freed (never saved into afterwards, also when the next task gets its
#         block), another task freed, a task discarded before it was published, task_page_task,
#         a misaligned area, and that a new task starts clean while another one's state is loaded.
#   disk  the default boot. The shell starts fputest.elf (A), which starts "fresh" children (clean
#         registers while A's own x87, then x87 and SSE, state is loaded; A's is the same afterwards)
#         and B. A and B each load their own x87 values, control word, XMM0-7 and MXCSR and spin
#         without a syscall until the kernel has come back to them from an interrupt, 300 times
#         with x87 only and 300 with both, then sleep 10 times and make 50 syscalls with both
#         loaded; after each, their arithmetic on the registers must give the results it gave
#         before. At least half of the spins must have taken 2 or more ticks (another task ran).
#         Samples in ring 3 with A's or B's spin marker in EDI must show that program's control
#         word, stack top, MXCSR and XMM0-7, and there must be some of each program in each kind
#         of spin. Then from the shell, each ended by a key: "dirty" ends with exit and "fault"
#         with a page fault, each right after loading a last XMM7; the program after each
#         ("afterexit", "afterfault", as many words, so the shell's command takes the same heap
#         blocks) gets the same task block and must start clean, and once the shell owns the FPU
#         again (fpu_owner in task.c, read at its address in the relinked kernel, see
#         lib/kernel-symbols.sh) the freed block must not hold that last XMM7 (the kernel must not
#         save the state of a task it freed). Last "mf": a zero divide with the exception unmasked,
#         then FWAIT, must end the program (the kernel logs "# fault 16").
#   pending  an unmasked x87 zero divide left pending by "fputest.elf pending <how>" (P) while another
#         program, "survivor" (W), runs with its own state: P is switched away with the error pending
#         by the timer in a spin without a syscall (preempt), by a sleep, or makes 50 syscalls; it
#         must come back with the error still pending and its own SSE state, and end at its FWAIT.
#         The debugger (lib/exceptions.py catch mf) must see #MF (vector 16) from ring 3 at that
#         FWAIT and process_terminate on P's process; W must keep its state, never see an error
#         pending (FNSTSW, then FWAIT) and have been switched away at a tick (P spins a few ticks
#         after W starts: the shell waits for a key and takes no ticks). "pendexit" and "pendfault" end
#         by exit / a page fault with the error pending: W as before, and the next program, which
#         gets the same task block, starts clean and its FWAIT doesn't fault. The shell, which
#         sleeps in syscall 33 and next gets the CPU on a key, doesn't check its own state: the
#         host case "freeowner" (fpu-owner.c) proves it doesn't inherit the error. Needs python3.
#   idle  fputest.elf as shell.elf on a Pentium III CPU model (SSE, no SSE2); the copies on consoles 2
#         to 4 only wait for a key. Console 1's copy, the only task that runs once they wait,
#         loads its state and sleeps in 100 ms steps until a key, so the kernel idles with
#         interrupts on. All 20 samples meanwhile (some halted in ring 0) must show its registers,
#         and its task block must not hold the state it loaded (the kernel saves
#         a program's state only when it switches to another one); after the key its arithmetic
#         must still be right, and a child it starts is clean.
#   grub  the idle case through the GRUB ISO (the disk's boot sector replaced by "jmp $"). Skipped
#         without the ISO tools (fails with RORTHOX_REQUIRE_ISO=1).
#   cpu   no FXSAVE/FXRSTOR (-cpu qemu32,-fxsr), then no SSE (-cpu qemu32,-sse): the kernel must stop
#         with its unsupported-CPU panic (the reason is on the debug log) before it changes CR0 or CR4
#         (MP, EM, TS, NE, OSFXSR and OSXMMEXCPT still clear) and before the shell starts. The
#         kernel decides by CPUID, which QEMU masks under KVM too.
# bin/os.bin itself must not change. In the disk, idle and grub cases, every sample must show the
# control register bits the kernel sets for the FPU (CR0 MP and NE set, EM and TS clear; CR4 OSFXSR
# and OSXMMEXCPT set, OSXSAVE clear). The fresh programs also check the x87 instruction and operand
# pointers (FNSTENV), which FXSAVE may store as zero: they must be zero, and a program's own or zero
# after its child ran.
#
# Env: HOST_CC=cc   BOOT_TIMEOUT=60   RUN_TIMEOUT=120   FPU_STATE_CASES="host disk pending idle grub cpu"
#      FPU_PENDING_CASES="preempt sleep syscall exit fault"

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"
CASES="${FPU_STATE_CASES:-host disk pending idle grub cpu}"
PENDING="${FPU_PENDING_CASES:-preempt sleep syscall exit fault}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/iso-check.sh
. ./scripts/tests/lib/kernel-symbols.sh

PROGRAM=programs/fputest/build/fputest.elf
host_begin fpu-state "$PROGRAM" build/kernelfull.o
rm -rf "${OUT:?}"/disk "$OUT"/pending "$OUT"/idle "$OUT"/grub "$OUT"/cpu-*
echo "fpu-state: kernel symbols"
kernel_symbols_or_stop "$OUT" fpu-state || exit 1
# The first task (console 1's shell, the head of the task list), the newest task (the end of the list), and
# the task whose FPU state is in the CPU (static in
# task.c).
TASK_HEAD=$SYM_TASK_HEAD
TASK_TAIL=$SYM_TASK_TAIL
FPU_OWNER=$(awk '$3 == "fpu_owner" { print $1 }' "$OUT/kernel-nm.txt")
# Where a task keeps its saved state.
printf '#include "task/task.h"\nchar task_fpu_offset[offsetof(struct task, fpu) + 1];\n' > "$OUT/fpu-offset.c"
TASK_FPU_OFFSET=
if i686-elf-gcc -std=gnu99 -ffreestanding -fno-common -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I build/config -c "$OUT/fpu-offset.c" \
        -o "$OUT/fpu-offset.o" > "$OUT/fpu-offset.log" 2>&1; then
    TASK_FPU_OFFSET=$(printf '%x' $((0x$(i686-elf-nm -S "$OUT/fpu-offset.o" | awk '$4 == "task_fpu_offset" { print $2 }') - 1)))
fi
echo "  fpu_owner ${FPU_OWNER:-not found}, struct task: fpu at ${TASK_FPU_OFFSET:-?}"

# What QEMU prints for each program's registers (XMM as two 64-bit halves, high first; lanes as in
# programs/fputest: xmm0 the dividends, xmm1 3.0, xmm2-7 lane j = id << 24 | register << 16 | j).
xmm() {
    local s="$2 4040000040400000 4040000040400000" i
    for i in 2 3 4 5 6 7; do
        s+=$(printf ' %02x%02x0003%02x%02x0002 %02x%02x0001%02x%02x0000' "$1" "$i" "$1" "$i" "$1" "$i" "$1" "$i")
    done
    echo "$s"
}
FCW_A=077f MXCSR_A=00003fa0 XMM_A=$(xmm 0x41 "40a0000040800000 400000003f800000")
FCW_B=0a7f MXCSR_B=00005fa0 XMM_B=$(xmm 0x42 "4130000041200000 4100000040e00000")
FCW_I=0e7f MXCSR_I=00007fa0 XMM_I=$(xmm 0x49 "4188000041800000 4160000041500000")

sample() {
    qemu_cmd "stop"
    qemu_cmd "info registers"
    qemu_cmd "cont"
}

# samples <monitor.log>: one line per register dump: cpl hlt edi fcw top mxcsr xmm0..7.
samples() {
    tr -d '\r' < "$1" | awk '
        function emit() { if (have) print cpl, hlt, edi, fcw, top, mx, x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7] }
        /^EAX=/ { emit(); have = 1; cpl = hlt = edi = fcw = top = mx = "-"; for (i = 0; i < 8; i++) x[i] = "- -" }
        !have { next }
        { for (i = 1; i <= NF; i++) {
              if ($i ~ /^EDI=/) edi = substr($i, 5)
              else if ($i ~ /^CPL=/) cpl = substr($i, 5)
              else if ($i ~ /^HLT=/) hlt = substr($i, 5)
              else if ($i ~ /^FCW=/) fcw = substr($i, 5)
              else if ($i ~ /^\[ST=/) { top = $i; gsub(/[^0-9]/, "", top) }
              else if ($i ~ /^MXCSR=/) mx = substr($i, 7)
              else if ($i ~ /^XMM0[0-7]=/) x[substr($i, 5, 1)] = substr($i, 7) " " $(i + 1)
          } }
        END { emit() }'
}

# memory <hex address> <bytes> <file>: save guest memory (VM running).
memory() {
    rm -f "$3"
    qemu_cmd "pmemsave 0x$1 $2 \"$3\""
    wait_file "$3" "$2"
}

read_word() { memory "$1" 4 "$D/word.bin" && od -An -tx4 -N4 "$D/word.bin" | tr -d ' \n'; }

# control <monitor.log>: CR0 and CR4 in every register dump. CR0: MP (1) and NE (5) set, EM
# (2) and TS (3) clear; CR4: OSFXSR (9) and OSXMMEXCPT (10) set, OSXSAVE (18) clear.
control() {
    tr -d '\r' < "$1" | awk '
        function hex(s,    v, i) { v = 0; for (i = 1; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", tolower(substr(s, i, 1))) - 1; return v }
        function bit(v, b) { return int(v / 2 ^ b) % 2 }
        { for (i = 1; i <= NF; i++) {
              if ($i ~ /^CR0=/) { n++; v = hex(substr($i, 5)); if (!bit(v, 1) || !bit(v, 5) || bit(v, 2) || bit(v, 3)) bad0++ }
              else if ($i ~ /^CR4=/) { m++; v = hex(substr($i, 5)); if (!bit(v, 9) || !bit(v, 10) || bit(v, 18)) bad4++ }
          } }
        END { print (n > 0 && n == m ? "seen" : "none") ", CR0 wrong " bad0 + 0 ", CR4 wrong " bad4 + 0 " (" n + 0 " samples)" }' > "$D/control.txt"
    sed 's/^/  control registers: /' "$D/control.txt"
    check "$C: every sample: CR0 MP NE set, EM TS clear; CR4 OSFXSR OSXMMEXCPT set, OSXSAVE clear" \
        "$D/control.txt" "seen, CR0 wrong 0, CR4 wrong 0"
}

# own_state <task>: whether the task's saved FPU image holds the control word or MXCSR of pattern I (the
# state the idle program loads): "saved" if the kernel saved its state, else "not saved".
own_state() {
    [ -n "$1" ] && [ -n "$TASK_FPU_OFFSET" ] || return 1
    memory "$(printf '%x' $((0x$1 + 0x$TASK_FPU_OFFSET)))" 512 "$D/task-fpu.bin" || return 1
    local fcw mxcsr
    fcw=$(od -An -tx2 -N2 "$D/task-fpu.bin" | tr -d ' ')
    mxcsr=$(od -An -tx4 -j24 -N4 "$D/task-fpu.bin" | tr -d ' ')
    if [ "$fcw" = "$FCW_I" ] || [ "$mxcsr" = "$MXCSR_I" ]; then echo saved; else echo "not saved"; fi > "$D/task-fpu.txt"
}

# look <seconds> <samples per look> <ere> [count]: until the debug log has <count> (default 1) lines matching
# <ere>, taking that many register samples between looks (none: just wait). A kernel panic or a QEMU that is
# gone ends it with 1.
look() {
    local limit=$1 deadline=$((SECONDS + $1)) per=$2 ere=$3 count=${4:-1} i
    while :; do
        [ "$(log_count "$ere")" -ge "$count" ] && return 0
        if grep -aqF "$Q_PANIC" "$Q_LOG"; then echo "  kernel panic while waiting for /$ere/"; return 1; fi
        qemu_running || { echo "  QEMU is not running, stopped waiting for /$ere/"; return 1; }
        ((SECONDS < deadline)) || { echo "  gave up after $limit s waiting for /$ere/"; return 1; }
        for ((i = 0; i < per; i++)); do sample; sleep 0.05; done
        [ "$per" -gt 0 ] || sleep 0.2
    done
}

# saw <name>: the program's "ok <n> <name>" is in the log. Programs run alongside each other and every one numbers its
# own results, so the name tells them apart, not the number.
saw() { check_that "$C: $1" grep -qaxE "ok [0-9]+ $1" "$Q_LOG"; }

# no_failed_result: no program wrote a "not ok" line (it names the check).
no_failed_result() {
    grep -a '^not ok ' "$Q_LOG" | sed 's/^/# /' || true
    check "$C: no program reported a failed check" "$Q_LOG" "not ok " absent
}

# step <command>...: run it if everything before it worked. A failed step counts, and no later one runs
# (they would wait for a program that never came).
step() {
    [ "$ready" = 1 ] || { status=1; return 0; }
    "$@" || { status=1; ready=0; }
}

# exchange <variable> <command> <who>: type a command whose program waits for a key; at its "# ready <who>", note
# the program's task in <variable>, send the key and wait for the program's end.
exchange() {
    start_program "$2"
    look "$RUN_TIMEOUT" 0 "^# ready $3\$" || return 1
    printf -v "$1" '%s' "$(read_word "$TASK_TAIL")"
    qemu_cmd "sendkey ret"
    end_program "$RUN_TIMEOUT"
}

# freed <task> <name> <last XMM7>: once the shell owns the FPU again (the kernel has switched to it
# after the program ended), the program's freed task block must not hold its last XMM7. The shell
# waits for a key without running, so only a key gives it the CPU again: one readline ignores
# (KEY_INSERT), typed every second until it owns the FPU.
freed() {
    local deadline=$((SECONDS + RUN_TIMEOUT)) nudged=-1
    [ -n "$1" ] && [ -n "$FPU_OWNER" ] || return 1
    until [ "$(read_word "$FPU_OWNER")" = "$SHELL_TASK" ]; do
        ((SECONDS < deadline)) && qemu_running || { echo "  the shell does not own the FPU"; return 1; }
        ((nudged == SECONDS)) || { qemu_cmd "sendkey insert"; nudged=$SECONDS; }
        sleep 0.1
    done
    memory "$1" 4096 "$D/freed-$2.bin" || return 1
    if grep -qaF -- "$3" "$D/freed-$2.bin"; then echo kept; else echo "not there"; fi > "$D/freed-$2.txt"
}

# driver: A starts its two "fresh" children and B; the four programs end, all the while sampled.
driver() {
    start_program "fputest.elf"
    look "$RUN_TIMEOUT" 5 "$Q_END_ERE" $((Q_ENDS + 4))
}

# x87_error: the zero divide with the exception unmasked ends the program at its FWAIT.
x87_error() {
    start_program "fputest.elf mf"
    end_program "$RUN_TIMEOUT"
    cp "$Q_RUN_LOG" "$D/mf.log"
}

host_case() {
    echo "fpu-state: host check of kernel/task/task.c"
    host_check fpu-owner -fsanitize=undefined -fno-sanitize=alignment -fno-sanitize-recover=all \
        -Wl,--wrap=kzalloc,--wrap=kfree -- \
        scripts/tests/host/fpu-owner.c scripts/tests/host/kalloc.c kernel/task/task.c kernel/memory/memory.c
    check "host: every ownership case passed" "$HOST_LOG" "fpu-owner host check: 0 of 12 cases failed" line
    check "host: no undefined behaviour" "$HOST_LOG" "runtime error" absent
}

disk_case() {
    C=disk D="$OUT/disk"
    mkdir -p "$D"
    cp bin/os.bin "$D/fpu.bin"
    mcopy -i "$D/fpu.bin" "$PROGRAM" ::
    echo "fpu-state: disk"
    status=0 ready=0 DIRTY_TASK= EXIT_TASK= FAULT_TASK= AFTER_TASK=
    qemu_start "$D/fpu.bin" "$D"
    if wait_shell "$BOOT_TIMEOUT"; then
        SHELL_TASK=$(read_word "$TASK_HEAD") && ready=1
    fi
    step driver
    step exchange DIRTY_TASK "fputest.elf dirty" "fputest dirty"
    step freed "$DIRTY_TASK" exit "EXIT FINAL STATE"
    step exchange EXIT_TASK "fputest.elf afterexit" "fputest fresh afterexit"
    step exchange FAULT_TASK "fputest.elf fault" "fputest fault"
    step freed "$FAULT_TASK" fault "FAULT FINAL STAT"
    step exchange AFTER_TASK "fputest.elf afterfault" "fputest fresh afterfault"
    step x87_error
    echo "exit=$status" > "$D/steps.txt"
    qemu_stop || true
    samples "$D/monitor.log" > "$D/samples.txt"
    control "$D/monitor.log"

    check "$C: every step ran" "$D/steps.txt" "exit=0" line
    local who
    for who in "fresh x87" "A after the x87 child" "A x87 windows" "B x87 windows" \
            "fresh sse" "A after the sse child" "A sse windows" "B sse windows" "A syscall windows" "B syscall windows" \
            "fresh afterexit" "fresh afterfault"; do
        saw "fputest $who"
    done
    for who in "A x87 windows" "B x87 windows" "A sse windows" "B sse windows"; do
        saw "fputest $who switched away"
    done
    awk -v fa="$FCW_A" -v ma="$MXCSR_A" -v xa="$XMM_A" -v fb="$FCW_B" -v mb="$MXCSR_B" -v xb="$XMM_B" '
        $1 != 3 { next }
        { x = $7; for (i = 8; i <= NF; i++) x = x " " $i }
        $3 == "f0410087" { n["A x87"]++; if ($4 != fa || $5 != 1) bad["A x87"]++ }
        $3 == "f0420087" { n["B x87"]++; if ($4 != fb || $5 != 1) bad["B x87"]++ }
        $3 == "f0410055" { n["A sse"]++; if ($4 != fa || $5 != 1 || $6 != ma || x != xa) bad["A sse"]++ }
        $3 == "f0420055" { n["B sse"]++; if ($4 != fb || $5 != 1 || $6 != mb || x != xb) bad["B sse"]++ }
        END { split("A x87,B x87,A sse,B sse", k, ",")
              for (i = 1; i <= 4; i++) print k[i] " samples " (n[k[i]] > 0 ? "seen" : "none") ", wrong " bad[k[i]] + 0
              for (i = 1; i <= 4; i++) print k[i] ": " n[k[i]] + 0 " samples" }
    ' "$D/samples.txt" > "$D/windows.txt"
    sed 's/^/# /' "$D/windows.txt"
    for who in "A x87" "B x87" "A sse" "B sse"; do
        check "$C: samples in $who spins show that program's registers" "$D/windows.txt" "$who samples seen, wrong 0" line
    done
    check "$C: the block freed at exit doesn't hold the program's last XMM7" "$D/freed-exit.txt" "not there" line
    check "$C: the block freed after the fault doesn't hold its last XMM7" "$D/freed-fault.txt" "not there" line
    [ -n "$EXIT_TASK" ] && [ "$EXIT_TASK" = "$DIRTY_TASK" ] && echo same > "$D/reuse-exit.txt" || echo differs > "$D/reuse-exit.txt"
    [ -n "$AFTER_TASK" ] && [ "$AFTER_TASK" = "$FAULT_TASK" ] && echo same > "$D/reuse-fault.txt" || echo differs > "$D/reuse-fault.txt"
    check "$C: afterexit got the task block of the program that exited" "$D/reuse-exit.txt" same line
    check "$C: afterfault got the task block of the program that faulted" "$D/reuse-fault.txt" same line
    saw "fputest mf error pending"
    check_that "$C: mf: the x87 error ended the program at FWAIT (#MF, vector 16)" test -n "$(kernel_lines 'fault 16' "$D/mf.log")"
    no_failed_result
    check "$C: no kernel panic" "$Q_LOG" "$Q_PANIC" absent
}

# key_when_running: send a key once the monitor reports the guest running again (the debugger has
# just continued it, and QEMU drops key presses while the guest is stopped).
key_when_running() {
    local i j seen
    for ((i = 0; i < 50; i++)); do
        seen=$(grep -a -c 'VM status' "$Q_OUT/monitor.log" || true)
        qemu_cmd "info status"
        for ((j = 0; j < 40; j++)); do   # the status line is in monitor.log once the monitor has answered
            [ "$(grep -a -c 'VM status' "$Q_OUT/monitor.log" || true)" -gt "$seen" ] && break
            sleep 0.05
        done
        if grep -a 'VM status' "$Q_OUT/monitor.log" | tail -n 1 | grep 'VM status: running' > /dev/null; then
            qemu_cmd "sendkey ret"
            return 0
        fi
        sleep 0.1
    done
    echo "  the guest did not run again after the debugger continued it"
    return 1
}

# pending_mf <how>: "fputest.elf pending <how>". The debugger (exceptions.py catch mf) waits at the
# #MF, #NM and #GP stubs from the key on; P must end at its FWAIT, then W gets a key and ends.
pending_mf() {
    local py i s=0
    start_program "fputest.elf pending $1"
    look "$RUN_TIMEOUT" 0 "^# ready fputest P $1\$" || return 1
    rm -f "$D/ready-$1"
    python3 -B scripts/tests/lib/exceptions.py catch "$SOCK" build/kernel.map "$D/catch-$1.txt" "$D/ready-$1" mf \
        > "$D/catch-$1.log" 2>&1 &
    py=$!
    for ((i = 0; i < 100; i++)); do [ -f "$D/ready-$1" ] && break; sleep 0.1; done
    [ -f "$D/ready-$1" ] && { key_when_running || true; }
    wait "$py" || s=1
    sed 's/^/  /' "$D/catch-$1.log"
    end_program "$RUN_TIMEOUT" || return 1
    cp "$Q_RUN_LOG" "$D/p-$1.log"
    key_when_running && end_program "$RUN_TIMEOUT" 2 && return "$s"
    return 1
}

# pending_end <exit|fault>: "fputest.elf pend<how>" ends with the error pending. Once it is gone (its task block
# is free by then), W gets a key.
pending_end() {
    local task
    start_program "fputest.elf pend$1"
    look "$RUN_TIMEOUT" 0 "^# ready fputest pend$1\$" || return 1
    task=$(read_word "$TASK_TAIL")
    printf -v "PEND_$1" '%s' "$task"
    qemu_cmd "sendkey ret"
    end_program "$RUN_TIMEOUT" || return 1
    qemu_cmd "sendkey ret"
    end_program "$RUN_TIMEOUT" 2
}

# pending_case: an unmasked x87 error left pending across switches (programs/fputest pending,
# survivor, pendexit, pendfault), with the debugger on the exception stubs for the #MF cases.
GDB_DIR=
gdb_cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; GDB_DIR=; }
pending_case() {
    C=pending D="$OUT/pending"
    mkdir -p "$D"
    cp bin/os.bin "$D/fpu.bin"
    mcopy -i "$D/fpu.bin" "$PROGRAM" ::
    echo "fpu-state: pending"
    command -v python3 > /dev/null || { echo "fpu-state: python3 not found" >&2; exit 1; }
    status=0 ready=0 PEND_exit= PEND_fault= AFTER_exit= AFTER_fault=
    GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
    Q_CLEANUP=gdb_cleanup
    SOCK="$GDB_DIR/gdb"
    QEMU_FLAGS="-gdb unix:$SOCK,server=on,wait=off" qemu_start "$D/fpu.bin" "$D"
    if wait_shell "$BOOT_TIMEOUT"; then
        SHELL_TASK=$(read_word "$TASK_HEAD") && ready=1
    fi
    local how
    for how in $PENDING; do
        case "$how" in
            preempt | sleep | syscall) step pending_mf "$how" ;;
            exit | fault) step pending_end "$how"
                step exchange "AFTER_$how" "fputest.elf after$how" "fputest fresh after$how" ;;
            *) echo "fpu-state: unknown pending case $how" >&2; exit 2 ;;
        esac
    done
    echo "exit=$status" > "$D/steps.txt"
    qemu_stop || true
    gdb_cleanup

    check "$C: every step ran" "$D/steps.txt" "exit=0" line
    for how in $PENDING; do
        [[ $how =~ ^(preempt|sleep|syscall)$ ]] || continue
        local r="$D/catch-$how.txt"
        saw "fputest P $how"
        check_that "$C $how: P ended with a fault, vector 16" test -n "$(kernel_lines 'fault 16' "$D/p-$how.log")"
        check "$C $how: the exception is #MF (vector 16)" "$r" "PASS stub_vector" line
        check "$C $how: from ring 3" "$r" "PASS cpu_ring3" line
        check "$C $how: at FWAIT" "$r" "PASS faulting_instruction" line
        check "$C $how: interrupt_handler got the right vector and frame" "$r" "PASS handler_frame" line
        check "$C $how: process_terminate on the faulting task's process" "$r" "PASS process_terminated" line
        survived "$how"
    done
    for how in $PENDING; do
        [[ $how =~ ^(exit|fault)$ ]] || continue
        local p="PEND_$how" a="AFTER_$how"
        saw "fputest pend$how"
        survived "$how"
        saw "fputest fresh after$how"
        [ -n "${!a}" ] && [ "${!a}" = "${!p}" ] && echo same > "$D/reuse-$how.txt" || echo differs > "$D/reuse-$how.txt"
        check "$C: after$how got the task block of the program that ended with the error pending" \
            "$D/reuse-$how.txt" same line
    done
    no_failed_result
    check "$C: no kernel panic" "$Q_LOG" "$Q_PANIC" absent
}

# survived <how>: W kept its state, never had an error pending and was switched away from while P was alive.
survived() {
    saw "fputest W $1"
    saw "fputest W $1 switched away"
}

# cpu_case <name> <cpu> <message>: the kernel must stop with <message> before it changes CR0 or CR4.
cpu_case() {
    C=cpu-$1 D="$OUT/cpu-$1"
    echo "fpu-state: $C ($2)"
    mkdir -p "$D"
    cp bin/os.bin "$D/fpu.bin"
    QEMU_CPU=$2 qemu_start "$D/fpu.bin" "$D"
    local status=0
    # The panic line is written byte by byte: a poll can land in the middle of it, between "[PANIC]: " and the
    # reason. Look once more before calling that a failure.
    wait_log "$3" "$BOOT_TIMEOUT" || { sleep 0.5; grep -qaF -- "$3" "$Q_LOG"; } || status=1
    qemu_cmd "info registers"
    echo "exit=$status" > "$D/steps.txt"
    qemu_stop || true   # the dump of the registers is in monitor.log before it quits
    # The bits fpu_init sets or clears: CR0 MP (1), EM (2), TS (3), NE (5); CR4 OSFXSR (9),
    # OSXMMEXCPT (10). Before it, all of them are clear.
    tr -d '\r' < "$D/monitor.log" | awk '
        function hex(s,    v, i) { v = 0; for (i = 1; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", tolower(substr(s, i, 1))) - 1; return v }
        function bit(v, b) { return int(v / 2 ^ b) % 2 }
        { for (i = 1; i <= NF; i++) {
              if ($i ~ /^CR0=/) { v = hex(substr($i, 5)); cr0 = bit(v, 1) bit(v, 2) bit(v, 3) bit(v, 5) }
              else if ($i ~ /^CR4=/) { v = hex(substr($i, 5)); cr4 = bit(v, 9) bit(v, 10) }
          } }
        END { print "CR0 MP EM TS NE " (cr0 == "" ? "?" : cr0) ", CR4 OSFXSR OSXMMEXCPT " (cr4 == "" ? "?" : cr4) }' > "$D/control.txt"
    sed 's/^/  /' "$D/control.txt"
    check "$C: every step ran" "$D/steps.txt" "exit=0" line
    check "$C: the kernel stopped with: $3" "$Q_LOG" "$3"
    check "$C: CR0 and CR4 as before (the FPU bits not set)" "$D/control.txt" \
        "CR0 MP EM TS NE 0000, CR4 OSFXSR OSXMMEXCPT 00" line
    check "$C: the shell did not start" "$Q_LOG" "# ready shell" absent
    check "$C: no CPU exception in the kernel" "$Q_LOG" "exception:" absent
}

# idle_case <case> <image> <cpu> [qemu flags]
idle_case() {
    C=$1 D="$OUT/$1"
    echo "fpu-state: $C"
    local status=0 i
    QEMU_CPU=$3 QEMU_FLAGS="${4:-}" qemu_start "$2" "$D"
    {
        wait_log '^# ready fputest I$' "$BOOT_TIMEOUT" &&
        for ((i = 0; i < 20; i++)); do sample; sleep 0.1; done &&
        { own_state "$(read_word "$TASK_HEAD")" || echo "not read" > "$D/task-fpu.txt"; } &&
        qemu_cmd "sendkey ret" &&
        wait_log '^(not )?ok [0-9]+ fputest (fresh idle|I after the child)( #.*)?$' "$RUN_TIMEOUT" 2
    } || status=1
    echo "exit=$status" > "$D/steps.txt"
    qemu_stop || true
    samples "$D/monitor.log" > "$D/samples.txt"
    control "$D/monitor.log"
    awk -v f="$FCW_I" -v m="$MXCSR_I" -v xi="$XMM_I" '
        { x = $7; for (i = 8; i <= NF; i++) x = x " " $i; n++ }
        $1 == 0 && $2 == 1 { halted++ }
        $4 != f || $5 != 1 || $6 != m || x != xi { bad++ }
        END { print "samples " n + 0 ", halted in ring 0 " (halted > 0 ? "yes" : "no") ", wrong " bad + 0 }
    ' "$D/samples.txt" > "$D/idle.txt"
    sed 's/^/  /' "$D/idle.txt"
    check "$C: every step ran" "$D/steps.txt" "exit=0" line
    check "$C: 20 samples while it sleeps, some halted, all with its registers" "$D/idle.txt" \
        "samples 20, halted in ring 0 yes, wrong 0" line
    check "$C: its saved FPU image doesn't hold the state it loaded (no FPU work on a return to the same task)" \
        "$D/task-fpu.txt" "not saved" line
    saw "fputest I idle"
    saw "fputest fresh idle"
    saw "fputest I after the child"
    no_failed_result
    check "$C: no kernel panic" "$Q_LOG" "$Q_PANIC" absent
}

for c in $CASES; do
    case "$c" in
        host) host_case ;;
        disk) disk_case ;;
        pending) pending_case ;;
        cpu)
            cpu_case fxsr qemu32,-fxsr "Unsupported CPU: no FXSAVE"
            cpu_case sse qemu32,-sse "Unsupported CPU: no SSE"
            ;;
        idle | grub)
            mkdir -p "$OUT/$c"
            cp bin/os.bin "$OUT/$c/fpu.bin"
            mattrib -i "$OUT/$c/fpu.bin" -r ::shell.elf
            mcopy -o -i "$OUT/$c/fpu.bin" "$PROGRAM" ::shell.elf
            if [ "$c" = idle ]; then
                idle_case idle "$OUT/idle/fpu.bin" pentium3
            elif iso_check "$OUT/grub" "fpu-state grub"; then
                # "jmp $" in place of the boot sector's first bytes: only GRUB can start the kernel.
                printf '\xeb\xfe' | dd of="$OUT/grub/fpu.bin" bs=1 count=2 conv=notrunc status=none
                idle_case grub "$OUT/grub/fpu.bin" qemu32 "-boot d -cdrom bin/rorthox.iso"
            else
                [ $? -eq 77 ] || { check_failed "fpu-state grub: an up-to-date GRUB ISO exists (see above)"; }
            fi
            ;;
        *) echo "fpu-state: unknown case $c" >&2; exit 2 ;;
    esac
done

host_end
