# The CPU's halt state through the QEMU monitor: hardware state with no other interface (a panic
# stops the machine in PAUSE: HLT, interrupts off). Source it after scripts/qemu-lib.sh.
#
#   wait_halted <file> [tries]   poll "info registers" (every 0.25 s, 40 tries unless given) until the
#                                CPU shows HLT=1, then write to <file>: "halted" and "interrupts off"
#                                (EFLAGS.IF clear) for what holds, "eip=<hex>" (RIP on x86-64) and
#                                "cr3=<hex>". With no halt in time the file lacks "halted". Prints the
#                                register line.
wait_halted() {
    local i regs= eflags seen
    seen=$(grep -a -c 'HLT=' "$Q_OUT/monitor.log" 2> /dev/null) || seen=0   # earlier register lines don't count
    for ((i = 0; i < ${2:-40}; i++)); do
        qemu_running || break
        qemu_cmd "info registers"
        screen_snapshot      # a monitor round trip: the registers are in monitor.log after it
        regs=$(grep -a -o '[ER]IP=[0-9a-f]* [ER]FL=[0-9a-f]* .*HLT=[01]' "$Q_OUT/monitor.log" | tail -n +$((seen + 1)) | tail -1 || true)
        echo "$regs" | grep -q 'HLT=1' && break
        sleep 0.25
    done
    eflags=$(echo "$regs" | sed -n 's/^[ER]IP=[0-9a-f]* [ER]FL=\([0-9a-f]*\).*/\1/p')
    {
        echo "$regs" | grep -q 'HLT=1' && echo "halted"
        [ -n "$eflags" ] && (( (16#$eflags & 0x200) == 0 )) && echo "interrupts off"
        echo "eip=$(echo "$regs" | sed -n 's/^[ER]IP=\([0-9a-f]*\).*/\1/p')"
        echo "cr3=$(grep -a -o 'CR3=[0-9a-f]*' "$Q_OUT/monitor.log" | tail -n +$((seen + 1)) | tail -1 | cut -d= -f2)"
    } > "$1" || true
    echo "  registers: ${regs:-none}"
}

# idle <name>: stop the VM and look at the CPU; if it is halted keep the sample in $OUT/<name>.txt,
# else let it run on (the stop landed in a handler) and look again, up to SAMPLE_TRIES (20) times.
# Leaves the VM running. Needs $OUT, the test's output directory.
idle() {
    local try
    for ((try = 1; try <= ${SAMPLE_TRIES:-20}; try++)); do
        qemu_cmd "stop"
        wait_halted "$OUT/$1.txt" 1 > /dev/null
        qemu_cmd "cont"
        grep -qx halted "$OUT/$1.txt" && return 0
        sleep 0.1
    done
    return 1
}

# in_idle <name>: the sample is halted right after the idle loop's hlt (the next instruction after
# it), with interrupts on. Needs $PAUSE_RESUME: IRQ_ON_AND_PAUSE + 2, 8 hex digits.
in_idle() {
    grep -qx halted "$OUT/$1.txt" && ! grep -qx 'interrupts off' "$OUT/$1.txt" &&
        grep -qx "eip=$PAUSE_RESUME" "$OUT/$1.txt"
}
