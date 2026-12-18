#!/usr/bin/env bash
#
# A CPU exception in kernel code, and a double fault from anywhere, must stop the machine with
# one line on debugcon:
#   exception: vector=0xVVVVVVVV error=0xEEEEEEEE[ cr2=0xAAAAAAAA for a page fault]
# then PANIC("Kernel exception") and a halt with interrupts off. No program may be ended or
# scheduled for it. A second exception or an NMI after that must go straight back to the halt
# without printing anything.
#
# Each case boots a fresh copy of bin/os.bin (with programs/faulttest added as fault.elf) with
# QEMU's gdbstub on a Unix socket; scripts/tests/lib/exceptions.py does the debugger side.
# bin/os.bin itself must not change.
#   early   right after idt_load (paging off, no task yet) the debugger puts a ud2 in the kernel's
#           path: #UD in ring 0, before kernel_page()/task state exist
#   nested  the same, and a ud2 at PANIC's first instruction: the second #UD must halt directly
#   kpf     at the idle shell's key wait (a key readline ignores makes it call syscall 33 again,
#           shell page directory loaded) the debugger clears one page's present bit and makes
#           isr80h_handler write to that page: #PF in ring 0 with
#           a CPU error code and cr2, then an NMI into the halted kernel
#   kpfsys  the same fault one call deeper, in syscall_dispatch: the dispatcher has recorded the call,
#           so the report names it (syscall: 33 getkey_wait()) with its argument words
#   df      the debugger clears the present bit of the #GP gate, then fault.elf runs "cli" in
#           ring 3: #GP can't be delivered, which makes a double fault from ring 3
#   reentry an image without shell.elf panics (a plain PANIC, no exception); the debugger puts a ud2
#           at the start of panic_report: the #UD makes a second PANIC while the first one's report
#           is being written. It must print one line and halt, with the first panic still the one
#           on the screen and on debugcon
#
# (No user pointer can make a kernel #PF any more: every syscall reads user memory through a
# checked copy, see user-pointers.sh. That's why kpf needs the debugger to make one.)
#
# The panic report on debugcon (see panic_report in kernel/arch/i686/panic.c) is read too: its backtrace, named through
# scripts/symbolize.sh, must lead with the function the debugger broke (early: and then the address idt_init returns to),
# the #PF line must decode the error code (kpf writes to a page that is not present), and the
# kernel log lines it ends with must be the live log's last lines. build/kernel.map and bin/kernel.debug must
# agree on where the functions are.
#
# The panic screen must show the reason. Where the screen puts file and line is panic-screen.sh's
# business, and the program ending (or not) is read from the debug log ("# end", "# fault").
#
# Needs python3. Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)  STEP_TIMEOUT=20
#      KERNEL_EXCEPTION_CASES="early nested kpf kpfsys df reentry"

set -euo pipefail
cd "$(dirname "$0")/../.."
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
STEP_TIMEOUT="${STEP_TIMEOUT:-20}"
CASES="${KERNEL_EXCEPTION_CASES:-early nested kpf kpfsys df reentry}"
. ./scripts/qemu-lib.sh
. ./scripts/tests/lib/halt-state.sh
. ./scripts/tests/lib/backtrace.sh

OUT=${RORTHOX_TEST_ROOT:-build/tests}/kernel-exceptions
PROGRAM=programs/faulttest/build/faulttest.elf
rm -rf "$OUT"
mkdir -p "$OUT"
command -v python3 > /dev/null || { echo "kernel-exceptions: python3 not found" >&2; exit 1; }
[ -f "$PROGRAM" ] || { echo "kernel-exceptions: $PROGRAM not found, run 'make all' first" >&2; exit 1; }

# debugger <log> <args...>: run exceptions.py, keep its output, return its status.
debugger() {
    local log="$1" status
    shift
    if python3 -B scripts/tests/lib/exceptions.py "$@" > "$log" 2>&1; then status=0; else status=$?; fi
    sed 's/^/  /' "$log"
    return "$status"
}

# counts <file>: number of exception lines, panics and process ends on debugcon.
counts() {
    {
        echo "exceptions=$(log_count '^exception: ')"
        echo "panics=$(log_count '\[PANIC\]')"
        echo "located=$(log_count ' at [^ ]+\.c:[0-9]+')"   # PANIC got a file and a line (none pinned)
        echo "ends=$(log_count '^# (end|fault) ')"
        echo "nested=$(log_count '^exception during the panic report')"
    } > "$1"
}

# panic_shown <seconds>: the panic line on debugcon, then the reason on the screen (drawn after it).
panic_shown() {
    wait_log '\[PANIC\]: Kernel exception' "$1" && wait_screen "Reason: Kernel exception" "$1"
}

# key_when_running: send a key once the monitor reports the guest running again. The debugger
# has just continued it, and QEMU drops key presses that arrive while the guest is stopped.
key_when_running() {
    local i seen
    seen=$(grep -a -c 'VM status' "$Q_OUT/monitor.log" || true)
    for ((i = 0; i < 50; i++)); do
        qemu_cmd "info status"
        screen_snapshot      # a monitor round trip: the status line is in monitor.log after it
        # grep reads everything: with -q it could stop early, tail would then die of SIGPIPE and
        # pipefail would turn a match into a failure.
        if grep -a 'VM status' "$Q_OUT/monitor.log" | tail -n +$((seen + 1)) | grep 'VM status: running' > /dev/null; then
            qemu_cmd "sendkey k"
            return 0
        fi
        sleep 0.1
    done
    echo "  the guest did not run again after the debugger continued it"
    return 1
}

# backtrace_facts <case> <injected address> <caller address or empty>: frames.txt (symbolize.sh's output) and
# facts.txt, one line per fact that holds. #0 is the address the debugger injected the fault at, and symbolize.sh
# names the function nm puts there. With a caller address given (the return address the debugger read from the
# stack frame), #1 is that address, named for the function nm puts at the call, one byte back.
backtrace_facts() {
    local d="$OUT/$1" injected="$2" caller="${3:-}" a0 f0 f1 a1
    : > "$d/facts.txt"
    symbolized "$d/debugcon.log" "$d/frames.txt" && echo "symbolize ran" >> "$d/facts.txt"
    a0=$(frame_address "$d/debugcon.log" 0)
    [ -n "$a0" ] && [ -n "$injected" ] && (( a0 == injected )) && echo "#0 is the injected address" >> "$d/facts.txt"
    f0=$(frame_function "$d/frames.txt" 0)
    [ -n "$f0" ] && [ "$f0" = "$(function_at bin/kernel.debug "$injected")" ] && echo "#0 names the injected function" >> "$d/facts.txt"
    grep -qE '^#0 [^ ]+ [^ ]+:[0-9]+$' "$d/frames.txt" && echo "#0 has file and line" >> "$d/facts.txt"
    if [ -n "$caller" ]; then
        a1=$(frame_address "$d/debugcon.log" 1)
        f1=$(frame_function "$d/frames.txt" 1)
        [ -n "$a1" ] && (( a1 == caller )) && echo "#1 is the caller's address" >> "$d/facts.txt"
        [ -n "$f1" ] && [ "$f1" != "$f0" ] && [ "$f1" = "$(function_at bin/kernel.debug $((caller - 1)))" ] &&
            echo "#1 names the caller" >> "$d/facts.txt"
    fi
    return 0
}

# report_log_matches_live <debugcon log>: the report's "log:" lines (indented copies of the kernel log's last
# lines) against the log lines that came out live before [PANIC]. The report also keeps lines below the live
# level, so only the report lines that were printed live are compared: they must be the live log's last lines, in
# order. Prints one fact line.
report_log_matches_live() {
    tr -d '\r' < "$1" | awk '
        /\[PANIC\]/ { panicked = 1; next }
        !panicked && /^[A-Z] \[[0-9]+\] / { live[n++] = $0; isl[$0] = 1; next }
        panicked && /^log:/ { inlog = 1; next }
        panicked && inlog { if (sub(/^  /, "")) rep[m++] = $0; else inlog = 0 }
        END {
            for (i = 0; i < m; i++) if (rep[i] in isl) r[k++] = rep[i]
            if (k == 0) { print "no live line in the report log"; exit }
            for (i = 0; i < k; i++) if (r[i] != live[n - k + i]) { print "report log differs from the live log at line " i + 1; exit }
            print "report log is the tail of the live log (" k " lines)"
        }'
}

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/kernel-exceptions.bin"
mcopy -i "$OUT/kernel-exceptions.bin" "$PROGRAM" ::fault.elf
# On every exit (an error, TERM) stop QEMU, then remove the gdb socket directory.
GDB_DIR=
cleanup() { [ -z "$GDB_DIR" ] || rm -rf "$GDB_DIR"; }
Q_CLEANUP=cleanup
trap qemu_exit EXIT
GDB_DIR=$(mktemp -d --tmpdir rorthox-gdb.XXXXXX)
SOCK="$GDB_DIR/gdb"

case_start() {
    D="$OUT/$1"
    mkdir -p "$D"
    echo "kernel-exceptions: $1"
    rm -f "$SOCK"
    QEMU_FLAGS="-gdb unix:$SOCK,server=on,wait=off ${2:-}" qemu_start "${3:-$OUT/kernel-exceptions.bin}" "$D"
}

# early / nested: #UD in ring 0 before paging and before any task.
run_early() {
    local c="$1" status
    case_start "$c" "-S"
    if debugger "$D/early.log" early "$SOCK" build/kernel.map "$D/early.txt" $([ "$c" = nested ] && echo nested); then
        status=0
    else
        status=$?
    fi
    echo "exit=$status" > "$D/status.txt"
    [ "$c" = early ] && { panic_shown "$STEP_TIMEOUT" || true; }
    wait_halted "$D/halt.txt"
    qemu_stop || true
    counts "$D/counts.txt"
    local r="$D/early.txt"
    check "$c: debugger session finished without errors"           "$D/status.txt" "exit=0" line
    check "$c: stopped after idt_load: paging off, IF=0, no task"   "$r" "PASS after_idt_load" line
    check "$c: ud2 entered the #UD stub from ring 0"                "$r" "PASS ud2_stub" line
    check "$c: interrupt_handler got vector 6, error 0"             "$r" "PASS ud2_handler_frame" line
    check "$c: PANIC(\"Kernel exception\")"                         "$r" "PASS ud2_panic" line
    check "$c: CR3 untouched by the exception path"                 "$r" "PASS cr3_untouched" line
    check "$c: CPU halted"                                          "$D/halt.txt" "halted" line
    check "$c: interrupts off"                                      "$D/halt.txt" "interrupts off" line
    if [ "$c" = early ]; then
        check "$c: exception line on debugcon"     "$D/debugcon.log" "exception: vector=0x00000006 error=0x00000000" line
        check "$c: one exception line"             "$D/counts.txt" "exceptions=1" line
        check "$c: panic message on debugcon"      "$D/debugcon.log" "[PANIC]: Kernel exception"
        check "$c: one panic"                      "$D/counts.txt" "panics=1" line
        check "$c: panic names a source file and line" "$D/counts.txt" "located=1" line
        check "$c: panic screen shows the reason" "$D/screen.txt" "Reason: Kernel exception" line
        check "$c: halted in PAUSE"                "$r" "PASS halted_in_pause" line
        backtrace_facts "$c" "$(sed -n 's/^NOTE injected=//p' "$r")" "$(sed -n 's/^NOTE caller=//p' "$r")"
        check "$c: symbolize.sh names the report's frames"  "$D/facts.txt" "symbolize ran" line
        check "$c: backtrace #0 is the faulting address"    "$D/facts.txt" "#0 is the injected address" line
        check "$c: #0 is named after the injected function" "$D/facts.txt" "#0 names the injected function" line
        check "$c: #0 has a file and a line"                "$D/facts.txt" "#0 has file and line" line
        check "$c: #1 is the address idt_init returns to"   "$D/facts.txt" "#1 is the caller's address" line
        check "$c: #1 is named after that call"             "$D/facts.txt" "#1 names the caller" line
    else
        check "$c: second ud2 (at PANIC) entered the #UD stub"         "$r" "PASS nested_stub" line
        check "$c: second exception went straight to PAUSE"            "$r" "PASS nested_straight_to_pause" line
        check "$c: one exception line only"        "$D/counts.txt" "exceptions=1" line
        check "$c: the second exception said so, once" "$D/counts.txt" "nested=1" line
        check "$c: no panic printed (PANIC never ran)" "$D/counts.txt" "panics=0" line
    fi
}

# kpf: a real #PF in ring 0 with the shell's page directory loaded (the debugger clears one PTE and
# makes isr80h_handler write to that page), then an NMI into the halted kernel.
run_kpf() {
    local status nmi_status="not run"
    case_start kpf
    if wait_shell "$BOOT_TIMEOUT"; then
        if debugger "$D/kpf.log" kpf "$SOCK" build/kernel.map "$D/kpf.txt" "$Q_MONITOR"; then status=0; else status=$?; fi
        echo "exit=$status" > "$D/status.txt"
        if [ "$status" = 0 ] && panic_shown "$STEP_TIMEOUT"; then
            wait_halted "$D/halt.txt"
            if debugger "$D/nmi.log" nmi "$SOCK" build/kernel.map "$D/nmi.txt"; then nmi_status=0; else nmi_status=$?; fi
            wait_halted "$D/halt-after-nmi.txt"
        fi
    fi
    echo "exit=$nmi_status" > "$D/nmi-status.txt"
    qemu_stop || true
    counts "$D/counts.txt"
    local r="$D/kpf.txt" n="$D/nmi.txt"
    check "kpf: debugger session finished without errors"        "$D/status.txt" "exit=0" line
    check "kpf: stopped in a syscall, PTE present before"        "$r" "PASS kpf_armed" line
    check "kpf: #PF stub from ring 0, error 2, eip at the write" "$r" "PASS kpf_stub" line
    check "kpf: CR2 is the cleared page"                         "$r" "PASS kpf_cr2" line
    check "kpf: interrupt_handler got vector 14, error, cr2"     "$r" "PASS kpf_handler_frame" line
    check "kpf: PANIC(\"Kernel exception\")"                     "$r" "PASS kpf_panic" line
    check "kpf: halted in PAUSE"                                 "$r" "PASS halted_in_pause" line
    check "kpf: CR3 untouched (the shell's directory)"           "$r" "PASS cr3_untouched" line
    check "kpf: exception line with vector 14, error 2 and cr2"  "$D/debugcon.log" "exception: vector=0x0000000e error=0x00000002 cr2=0x07fff000" line
    # The error code decoded: a write (the debugger's instruction stores) to a page that is not present.
    tr -d '\r' < "$D/debugcon.log" | grep -a 'not-present' > "$D/decoded.txt" || true
    check "kpf: report decodes the #PF as not-present"           "$D/decoded.txt" "not-present"
    check "kpf: report decodes the #PF as a write"               "$D/decoded.txt" "write"
    check "kpf: report does not call the write a read"           "$D/decoded.txt" "read" absent
    backtrace_facts kpf "$(sed -n 's/^NOTE injected=//p' "$r")"
    check "kpf: symbolize.sh names the report's frames"          "$D/facts.txt" "symbolize ran" line
    check "kpf: backtrace #0 is the faulting address"            "$D/facts.txt" "#0 is the injected address" line
    check "kpf: #0 is named after the injected function"         "$D/facts.txt" "#0 names the injected function" line
    report_log_matches_live "$D/debugcon.log" > "$D/loghas.txt"
    check "kpf: the report's log is the tail of the live log"    "$D/loghas.txt" "report log is the tail of the live log"
    check "kpf: panic message on debugcon"                       "$D/debugcon.log" "[PANIC]: Kernel exception"
    check "kpf: panic names a source file and line"              "$D/counts.txt" "located=1" line
    check "kpf: panic screen shows the reason"                   "$D/screen.txt" "Reason: Kernel exception" line
    check "kpf: CPU halted"                                      "$D/halt.txt" "halted" line
    check "kpf: interrupts off"                                  "$D/halt.txt" "interrupts off" line
    check "nmi: debugger session finished without errors"        "$D/nmi-status.txt" "exit=0" line
    check "nmi: halted before the NMI"                           "$n" "PASS halted_before_nmi" line
    check "nmi: NMI entered its stub from the halt loop"         "$n" "PASS nmi_stub" line
    check "nmi: interrupt_handler got vector 2 and the frame"    "$n" "PASS nmi_handler_vector" line
    check "nmi: went straight back to PAUSE, no other exception" "$n" "PASS nmi_straight_to_pause" line
    check "nmi: CPU halted again"                                "$D/halt-after-nmi.txt" "halted" line
    check "nmi: interrupts still off"                            "$D/halt-after-nmi.txt" "interrupts off" line
    check "nmi: no second exception line"                        "$D/counts.txt" "exceptions=1" line
    check "nmi: no second panic"                                 "$D/counts.txt" "panics=1" line
}

# kpfsys: the same #PF one call deeper, in syscall_dispatch, after the dispatcher published the call (kpf
# faults at isr80h_handler's first instruction, before any syscall is recorded): the report names the
# shell's getkey_wait call and its (empty) word list.
run_kpfsys() {
    local status
    case_start kpfsys
    if wait_shell "$BOOT_TIMEOUT"; then
        if debugger "$D/kpf.log" kpfsys "$SOCK" build/kernel.map "$D/kpf.txt" "$Q_MONITOR"; then status=0; else status=$?; fi
        echo "exit=$status" > "$D/status.txt"
        [ "$status" != 0 ] || panic_shown "$STEP_TIMEOUT" || true
        wait_halted "$D/halt.txt"
    fi
    qemu_stop || true
    tr -d '\r' < "$D/debugcon.log" | grep -a '^syscall: ' > "$D/syscall-line.txt" || true
    check "kpfsys: debugger session finished without errors"      "$D/status.txt" "exit=0" line
    check "kpfsys: the #PF in the dispatcher ended in PANIC"      "$D/kpf.txt" "PASS kpf_panic" line
    check "kpfsys: report names the syscall and its words"        "$D/syscall-line.txt" "syscall: 33 getkey_wait()" line
}

# df: #GP gate not present, ring-3 cli: double fault.
run_df() {
    local status
    case_start df
    rm -f "$D/ready"
    if wait_shell "$BOOT_TIMEOUT"; then
        type_line "fault.elf cli"
        if wait_log '^# ready faulttest$' "$STEP_TIMEOUT"; then
            python3 -B scripts/tests/lib/exceptions.py catch "$SOCK" build/kernel.map "$D/catch.txt" "$D/ready" df \
                > "$D/catch.log" 2>&1 &
            local py=$! i
            for ((i = 0; i < 100; i++)); do [ -f "$D/ready" ] && break; sleep 0.1; done
            [ -f "$D/ready" ] && { key_when_running || true; }
            if wait "$py"; then status=0; else status=$?; fi
            sed 's/^/  /' "$D/catch.log"
            echo "exit=$status" > "$D/status.txt"
            panic_shown "$STEP_TIMEOUT" || true
            wait_halted "$D/halt.txt"
        fi
    fi
    qemu_stop || true
    counts "$D/counts.txt"
    local r="$D/catch.txt"
    check "df: debugger session finished without errors"            "$D/status.txt" "exit=0" line
    check "df: #GP gate made not present"                           "$r" "PASS gp_gate_cleared" line
    check "df: entered the #DF stub (not #GP or #NP)"               "$r" "PASS stub_vector" line
    check "df: error code 0"                                        "$r" "PASS cpu_error_code" line
    check "df: saved CS is ring 3"                                  "$r" "PASS cpu_ring3" line
    check "df: interrupt_handler got vector 8, error 0"             "$r" "PASS handler_frame" line
    check "df: PANIC(\"Kernel exception\") although from ring 3"    "$r" "PASS kernel_panic" line
    check "df: halted in PAUSE, process_terminate never called"     "$r" "PASS halted_in_pause" line
    check "df: exception line on debugcon"          "$D/debugcon.log" "exception: vector=0x00000008 error=0x00000000" line
    check "df: one exception line"                  "$D/counts.txt" "exceptions=1" line
    check "df: panic message on debugcon"           "$D/debugcon.log" "[PANIC]: Kernel exception"
    check "df: one panic"                           "$D/counts.txt" "panics=1" line
    check "df: panic names a source file and line"  "$D/counts.txt" "located=1" line
    check "df: panic screen shows the reason"       "$D/screen.txt" "Reason: Kernel exception" line
    check "df: no process end or fault line" "$D/counts.txt" "ends=0" line
    check "df: program did not run on"              "$D/debugcon.log" "not ok" absent
    check "df: CPU halted"                          "$D/halt.txt" "halted" line
    check "df: interrupts off"                      "$D/halt.txt" "interrupts off" line
}

# reentry: a plain PANIC (no shell.elf), then a #UD inside its report: the second panic must stop at once.
run_reentry() {
    local status image="$OUT/no-shell.bin"
    cp bin/os.bin "$image"
    mattrib -i "$image" -r ::shell.elf
    mdel -i "$image" ::shell.elf
    case_start reentry "-S" "$image"
    if debugger "$D/reentry.log" reentry "$SOCK" build/kernel.map "$D/reentry.txt"; then status=0; else status=$?; fi
    echo "exit=$status" > "$D/status.txt"
    wait_log 'panic during the panic report' "$STEP_TIMEOUT" || true
    wait_screen "Reason: Failed to load shell.elf" "$STEP_TIMEOUT" || true
    wait_halted "$D/halt.txt"
    qemu_stop || true
    counts "$D/counts.txt"
    echo "reentries=$(log_count 'panic during the panic report')" >> "$D/counts.txt"
    check "reentry: debugger session finished without errors"  "$D/status.txt" "exit=0" line
    check "reentry: PANIC stopped, ud2 put into the report"    "$D/reentry.txt" "PASS reentry_armed" line
    check "reentry: halted in PAUSE"                           "$D/reentry.txt" "PASS halted_in_pause" line
    check "reentry: the second panic said so, once"           "$D/counts.txt" "reentries=1" line
    check "reentry: only one panic report"                     "$D/counts.txt" "panics=1" line
    check "reentry: the first panic is still on the screen"   "$D/screen.txt" "Reason: Failed to load shell.elf" line
    check "reentry: CPU halted"                                "$D/halt.txt" "halted" line
    check "reentry: interrupts off"                            "$D/halt.txt" "interrupts off" line
}

for c in $CASES; do
    case "$c" in
        early | nested) run_early "$c" ;;
        kpf) run_kpf ;;
        kpfsys) run_kpfsys ;;
        df) run_df ;;
        reentry) run_reentry ;;
        *) echo "kernel-exceptions: unknown case $c" >&2; exit 1 ;;
    esac
done
rm -rf "$GDB_DIR"

# The symbol file belongs to the image: the map the kernel was linked with and kernel.debug agree.
symbols_agree() {
    local name map debug
    for name in "$@"; do
        map=$(awk -v n="$name" '$2 == n && $1 ~ /^0x/ { print $1; exit }' build/kernel.map)
        debug=$(i686-elf-nm bin/kernel.debug 2> /dev/null | awk -v n="$name" '$3 == n { print $1; exit }' || true)
        [ -n "$map" ] && [ -n "$debug" ] && (( map == 16#$debug )) && echo "$name" || echo "$name differs: map ${map:-none}, kernel.debug ${debug:-none}"
    done
}
symbols_agree kernel_main isr80h_handler > "$OUT/symbols.txt"
check "kernel.debug and the map put kernel_main in the same place"   "$OUT/symbols.txt" "kernel_main" line
check "kernel.debug and the map put isr80h_handler in the same place" "$OUT/symbols.txt" "isr80h_handler" line

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
finish kernel-exceptions
