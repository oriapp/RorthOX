# Helpers for tests that boot RorthOX in a headless QEMU and drive it through the QEMU monitor.
# Source this file from a bash test script, then:
#
#   qemu_start <image> <outdir>   boot <image>; the debug log (debugcon, port 0xE9) goes to $Q_LOG = <outdir>/debugcon.log,
#                                 and the exit device (isa-debug-exit) is there, so a program can end QEMU.
#                                 Q_DRIVE_FILE, when set, is the drive's file= value instead of <image> (a blkdebug: spec),
#                                 Q_DRIVE_OPTS more drive options (throttling.bps-read=...); both are set before qemu_start
#   wait_screen <text> <seconds>  poll the VGA text screen until <text> shows up (returns 1 on timeout)
#   type_line <text>              type <text> and Enter on the PS/2 keyboard (type_text: without Enter; a tab
#                                 character in <text> is the Tab key)
#   qemu_cmd <monitor command>    send any QEMU monitor command
#   $Q_MONITOR                    the monitor's named pipe, for a helper (a debugger script) that must send a
#                                 command itself, e.g. a key right after it lets the guest run
#   screen_snapshot               refresh <outdir>/screen.txt from guest memory
#   qemu_stop                     save screen.txt and screen.ppm, quit QEMU (a failed check, and return 1, if QEMU failed or timed out)
#   check <description> <file> <text> [present|absent|line]
#                                 one check; every check is one TAP result line on stdout, "ok <n> <description>" or
#                                 "not ok <n> <description>" (n counts the checks of this script, from 1); the
#                                 failures are counted in $failures. A program's own TAP lines are in the debug log
#                                 and are read with tap_check; they are never printed here with their own numbers.
#                                 The default mode is a substring match: read kernel lines with kernel_lines,
#                                 program_status or Q_END_ERE (or check's "line" mode), never with it
#   finish <name>                 print the screen (as "# " lines), the plan "1..<n>" and the verdict; exits 1 if a check failed
#   qemu_require_tcg              skip the test (exit 77) under KVM, for checks that only hold under TCG
#   host_begin, host_check, host_cases, host_end   host checks (a C file built with kernel sources, run on the host); see the end of this file
#
# Test protocol (docs/testing.md): programs and the kernel write whole lines to the debug log, and these
# helpers read them. The log is append-only, so counting lines is sound (a screen row count is not).
#   log_count <ere>               how many log lines match <ere>
#   wait_log <ere> <seconds> [n]  until the log has at least n (default 1) lines matching <ere>; returns 1 at
#                                 once on a kernel panic ($Q_PANIC in the log) or when QEMU is gone
#   wait_shell [seconds]          until the shell prints "# ready shell" after the last run_program or start_program
#                                 (or at all, the first time). A foreground program holds the shell until it
#                                 ends; a command typed with " &" gives the prompt back at once
#   run_program <command> [secs]  type <command> at the shell and wait for the program's "# end <path>" line. Sets
#                                 Q_STATUS (the status the kernel logged in "# exit"; empty if there is none, e.g.
#                                 after a fault, or if it never ended) and
#                                 Q_RUN_LOG (the log lines written during the run). Call wait_shell first.
#   start_program <command>       the first half of run_program, for a program that waits for keys: type <command>
#                                 and note where its log lines start (track_program <name> only notes it, for
#                                 a command typed key by key)
#   end_program [secs] [n]       the second half: wait for the n-th "# end" (default 1) of the program start_program started
#   run_log                       refresh Q_RUN_LOG (the log since start_program) without waiting
#   wait_ready <who> <n> [secs]   until <who> has written its n-th "# ready <who>" since start_program (it waits for keys from then on).
#                                 The shell waits for a program it started, so it prints no prompt until the
#                                 program ends: the marker is all there is to wait for. A test that needs the
#                                 shell while its program still runs types "<command> &". Read the screen only
#                                 after the marker (a kernel line follows a program's end, so a screen read needs
#                                 a program that waits for a key after its last marker)
#   screen_dump <file>            the VGA page as 4000 raw bytes (character, attribute) in <file>
#   vga_row <dump> <row>          the characters of one row (trailing blanks cut)
#   vga_cells <dump> <row> <col> <n>   n cells as "ccaa" hex pairs (character, attribute), blank separated
#   vga_expect <attribute> <text> the cells <text> has in one attribute, in the same form (attribute: 2 hex digits)
#   vga_changed <dump> <dump>     the numbers (row * 80 + column) of the cells that differ, one per line
#   protocol_lines <file>         the test protocol lines of a debug or serial log ("# " notes, results, plans), serial CRs removed
#   klog_lines <file>             the kernel log lines ("I [<ticks>] <subsys>: <text>") of a debug or serial log, serial CRs removed
#   kernel_lines <words> [file]   the kernel's "# <words> ..." lines ("fault 16", "profile test") in <file> (default the
#                                 log), serial CRs removed; syscall 26 refuses every program line this would print
#   debug_exit_code [file]        the code of the last "# debug-exit <code>" line in <file> (default the log) that no
#                                 "# end" or "# exit" line follows, or nothing
#   program_status <name> [file]  the last "# exit <status> <path>" (written by the kernel) in <file> (default the
#                                 log) whose path ends in <name>: the only reader of that line
#   tap_check <label> [file]      one check: the TAP lines in <file> (default $Q_RUN_LOG, else $Q_LOG) have no
#                                 "not ok", and every run of results ends in a matching plan "1..n" (n >= 1)
#   check_that <description> <command...>   one check that passes when the command succeeds
#   check_failed <description>    a failed check where there was nothing to look at (a wait that ran out); QEMU's own
#                                 failures in qemu_stop and qemu_wait_exit are reported this way
#   tap_end <name>                the plan and the verdict (finish and host_end call it; a script that runs another
#                                 test after its own results prints just the plan with echo "1..$Q_CHECKS")
#   qemu_wait_exit <seconds>      wait for QEMU to end by itself (a program wrote the exit device); sets
#                                 Q_GUEST_STATUS from QEMU's exit status, trusted only when the log's last
#                                 "# debug-exit <code>" line says the same and no "# end" or "# exit" line
#                                 came after it (a QEMU start-up error also exits 1)
#
# qemu_start sets an EXIT trap that stops QEMU. A test that owns more (a debugger, a socket directory)
# sets Q_CLEANUP to the name of a function; the trap calls it after QEMU is stopped.
#
# The screen is read straight from the VGA text buffer at 0xB8000 ("pmemsave") and only where the screen is the
# feature (the tty, the panic screen, keyboard echo, the GRUB menu). It is not proof that something new happened: the
# typed command's echo contains its own arguments, older rows stay on the screen, and while the screen scrolls one
# row is briefly on it twice. Wait for the program's marker in the debug log (wait_log, run_program, wait_ready)
# and read the screen after that.
#
# Env: QEMU defaults to QEMU_SYSTEM from the build config   QEMU_FLAGS="extra flags"   QEMU_TIMEOUT=180 (hard limit per QEMU run, seconds)
#      RORTHOX_ACCEL=tcg|kvm|auto (default tcg) and QEMU_CPU defaults to QEMU_CPU_DEFAULT from the build config: see scripts/qemu-accel.sh. qemu_start
#      adds the accelerator and the CPU itself, and refuses QEMU_FLAGS that choose either. With KVM the
#      first monitor command is "info kvm", and qemu_stop fails a QEMU that didn't say it runs with KVM.
#      Q_SERIAL=none: the -serial backend for COM1 (e.g. file:<path>); a -serial in QEMU_FLAGS would be COM2.
#      Q_KERNEL=<file>: start that kernel through QEMU's Multiboot loader (-kernel, the path as given is the first
#      word of its command line) instead of the disk's boot sector; the disk stays drive 0. Q_APPEND: the rest of
#      the command line (-append, may hold spaces); unset means no -append.
# Needs only qemu-system-i386 and the base system tools (timeout, mkfifo, od, awk, grep, sed).

CONFIG_ENV="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/build/config/rorthox-config.env"
[ -f "$CONFIG_ENV" ] || { echo "missing $CONFIG_ENV; run make all first" >&2; exit 2; }
. "$CONFIG_ENV"
. "$(dirname "${BASH_SOURCE[0]}")/qemu-accel.sh"

QEMU="${QEMU:-${QEMU_SYSTEM:-qemu-system-i386}}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
failures=0    # failed checks
Q_CHECKS=0    # checks so far: the n of the TAP result lines
# The start of the kernel's panic line in the debug log (PANIC in kernel/arch/x86/panic_screen.c). It starts with ESC,
# and no program can write that byte to the log (syscall 26 refuses it, the kernel prints paths with '?').
Q_PANIC=$'\033[1m[PANIC]'

# VGA text memory is (character, attribute) pairs, 80 columns x 25 rows. Keep the characters,
# show anything that isn't printable ASCII as a space, and strip trailing spaces.
vga_to_text() {
    od -An -v -tu1 -w2 "$1" |
        awk '{ printf "%c", ($1 >= 32 && $1 < 127) ? $1 : 32 } NR % 80 == 0 { printf "\n" }' |
        sed 's/ *$//'
}

# The accelerator is chosen once: by the runner before any test starts, else here before this test's
# first QEMU. Exits 2 if RORTHOX_ACCEL=kvm and KVM doesn't work.
qemu_accel() {
    if [ -z "${RORTHOX_ACCEL_REASON:-}" ] || [[ ! ${RORTHOX_ACCEL:-} =~ ^(tcg|kvm)$ ]]; then
        accel_select || exit 2
    fi
}

# qemu_require_tcg: end the test as skipped (77) under KVM. For checks that only hold under TCG, such
# as the "Triple fault" line or "-d int" output being absent: KVM omits both.
qemu_require_tcg() {
    qemu_accel
    if [ "$RORTHOX_ACCEL" = kvm ]; then
        echo "skipped: this test only holds under TCG"
        exit 77
    fi
}

qemu_start() {
    Q_IMAGE="$1"
    Q_OUT="$2"
    [ -f "$Q_IMAGE" ] || { echo "$Q_IMAGE not found, run 'make all' first" >&2; exit 2; }
    accel_flags_ok "${QEMU_FLAGS:-}" || exit 2
    qemu_accel
    if [ "$RORTHOX_ACCEL" = kvm ]; then Q_ACCEL="$ACCEL_KVM_OPTS"; else Q_ACCEL=tcg; fi
    mkdir -p "$Q_OUT"
    Q_LOG="$Q_OUT/debugcon.log"
    Q_SHELLS=0 Q_STATUS= Q_RUN_LOG= Q_GUEST_STATUS=
    # The exit device, unless DEBUG_EXIT_PORT is 0 (config.mk: no device).
    Q_EXIT_DEVICE=()
    if [ "$((${DEBUG_EXIT_PORT:-0}))" -ne 0 ]; then
        Q_EXIT_DEVICE=(-device "isa-debug-exit,iobase=$DEBUG_EXIT_PORT,iosize=0x04")
    fi
    Q_KERNEL_ARGS=()
    if [ -n "${Q_KERNEL:-}" ]; then
        Q_KERNEL_ARGS=(-kernel "$Q_KERNEL")
        if [ -n "${Q_APPEND+set}" ]; then Q_KERNEL_ARGS+=(-append "$Q_APPEND"); fi
    fi
    rm -f "$Q_LOG" "$Q_OUT/screen.txt" "$Q_OUT/screen.ppm" "$Q_OUT/vga.bin" "$Q_OUT/monitor.log"
    # QEMU reads monitor commands from a named pipe, so this script can send them one at a time.
    Q_TMP="$(mktemp -d)"
    mkfifo "$Q_TMP/monitor"
    Q_MONITOR="$Q_TMP/monitor"
    # Open the pipe both ways first: QEMU's "<" then opens at once instead of waiting for a writer,
    # so a TERM before Q_PID is set can't leave that shell blocked forever (QEMU then ends at
    # QEMU_TIMEOUT). QEMU doesn't get this descriptor.
    exec 3<> "$Q_TMP/monitor"
    timeout "$QEMU_TIMEOUT" "$QEMU" -m "$QEMU_RAM_MIB" -display none -no-reboot \
        -accel "$Q_ACCEL" -cpu "${QEMU_CPU:-${QEMU_CPU_DEFAULT:-qemu32}}" \
        -drive "file=${Q_DRIVE_FILE:-$Q_IMAGE},format=raw,index=0,media=disk${Q_DRIVE_OPTS:+,$Q_DRIVE_OPTS}" \
        -debugcon "file:$Q_LOG" -serial "${Q_SERIAL:-none}" -monitor stdio \
        ${Q_EXIT_DEVICE[@]+"${Q_EXIT_DEVICE[@]}"} ${Q_KERNEL_ARGS[@]+"${Q_KERNEL_ARGS[@]}"} \
        ${QEMU_FLAGS:-} < "$Q_TMP/monitor" > "$Q_OUT/monitor.log" 2>&1 3<&- &
    Q_PID=$!
    trap 'qemu_exit' EXIT
    exec 3> "$Q_TMP/monitor"   # write-only now, so a command fails once QEMU is gone
    trap '' PIPE   # if QEMU is gone, writing a command fails instead of killing the script
    if [ "$RORTHOX_ACCEL" = kvm ]; then qemu_cmd "info kvm"; fi
}

# The EXIT trap: stop QEMU, then run the test's own cleanup (Q_CLEANUP), if any.
qemu_exit() {
    qemu_kill
    if [ -n "${Q_CLEANUP:-}" ]; then "$Q_CLEANUP" || :; fi
}

qemu_kill() {
    # Under set -e a failing kill or wait here would end the EXIT trap before the cleanup is done.
    if [ -n "${Q_PID:-}" ]; then kill "$Q_PID" 2> /dev/null || :; wait "$Q_PID" 2> /dev/null || :; fi
    Q_PID=
    [ -n "${Q_TMP:-}" ] && rm -rf "$Q_TMP"
    # Anything else this shell started and that still runs, e.g. the debugger it was waiting for when
    # TERM came: only this shell's own children (only EXIT traps call qemu_kill).
    pkill -TERM -P "$BASHPID" 2> /dev/null || :
    return 0
}

qemu_cmd() {
    echo "$*" >&3 2> /dev/null || true
}

qemu_running() {
    [ -n "${Q_PID:-}" ] && kill -0 "$Q_PID" 2> /dev/null
}

# wait_file <file> <size>: wait up to 10 s for QEMU to finish writing <file>.
wait_file() {
    local i
    for ((i = 0; i < 100; i++)); do
        [ -f "$1" ] && [ "$(wc -c < "$1")" -ge "$2" ] && return 0
        qemu_running || return 1
        sleep 0.1
    done
    return 1
}

screen_snapshot() {
    rm -f "$Q_OUT/vga.bin"
    # Quote file names: the monitor would parse "4000 /tmp/x" as the expression 4000/tmp.
    qemu_cmd "pmemsave 0xb8000 4000 \"$Q_OUT/vga.bin\""
    wait_file "$Q_OUT/vga.bin" 4000 && vga_to_text "$Q_OUT/vga.bin" > "$Q_OUT/screen.txt"
    return 0
}

wait_screen() {
    local text="$1" deadline=$((SECONDS + $2))
    while ((SECONDS < deadline)); do
        if ! qemu_running; then
            echo "  QEMU is not running, stopped waiting for \"$text\""
            return 1
        fi
        screen_snapshot
        if grep -qF -- "$text" "$Q_OUT/screen.txt" 2> /dev/null; then
            echo "  \"$text\" on screen after ${SECONDS} s"
            return 0
        fi
        sleep 0.5
    done
    echo "  gave up waiting for \"$text\" after $2 s"
    return 1
}

# kernel_config <NAME>: the value of a kernel config macro as the kernel is compiled (the preprocessor with the kernel
# headers, so it does not matter where the macro is defined or how it is written), as a plain integer. Prints nothing
# and returns 1 when the macro is missing or not an integer expression, so a test that needs it stops on an error
# instead of going on with an empty value.
kernel_config() {
    local text
    text=$(printf '#include "config.h"\n%s\n' "$1" |
        i686-elf-gcc -E -P -std=gnu99 -ffreestanding -I build/config -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -x c - 2> /dev/null | tail -n 1) || return 1
    [[ "$text" =~ ^[0-9\(\)\ +*-]+$ ]] || { echo "  kernel_config: $1 is not an integer in the kernel headers" >&2; return 1; }
    echo $((text))
}

# log_count <ere>: the number of lines in the debug log that match <ere>.
log_count() {
    local n
    n=$(grep -acE -- "$1" "$Q_LOG" 2> /dev/null) || :
    echo "${n:-0}"
}

# wait_log <ere> <seconds> [count]: wait until the debug log has at least <count> (default 1) lines matching <ere>.
# A match wins over everything; then a kernel panic or a QEMU that is gone ends the wait with 1.
wait_log() {
    local ere="$1" deadline=$((SECONDS + $2)) count="${3:-1}"
    while :; do
        [ "$(log_count "$ere")" -ge "$count" ] && return 0
        if grep -aqF "$Q_PANIC" "$Q_LOG" 2> /dev/null; then
            echo "  kernel panic while waiting for /$ere/"
            return 1
        fi
        if ! qemu_running; then
            echo "  QEMU is not running, stopped waiting for /$ere/"
            return 1
        fi
        if ((SECONDS >= deadline)); then
            echo "  gave up after $2 s waiting for /$ere/"
            return 1
        fi
        sleep "${Q_LOG_POLL:-0.2}"
    done
}

# wait_shell [seconds]: a "# ready shell" newer than the last command run_program typed.
wait_shell() {
    wait_log '^# ready shell$' "${1:-60}" $((Q_SHELLS + 1))
}

# protocol_lines <file>: the test protocol lines of <file>, a debug-port or serial log: notes, results and plans.
# Serial lines end in CR LF, so the CR goes. The kernel's own log lines never start like these.
protocol_lines() {
    tr -d '\r' < "$1" | grep -aE '^(# |ok |not ok |1\.\.)' || true
}

# klog_lines <file>: the kernel's log lines of a debug-port or serial log: "<L> [<ticks>] <subsys>: <text>", CRs removed.
klog_lines() {
    tr -d '\r' < "$1" | grep -aE '^[EWID] \[[0-9]+\] [^:]+: ' || true
}

# kernel_lines <words> [file]: the kernel's test protocol lines that start with "# <words>" (a whole word: "# end" and
# "# end 0:/x", never "# endless") in <file>, default the log, CRs removed. Use it, not a grep of its own, for any
# read of a kernel line: syscall 26 refuses every program line that starts like one of these.
kernel_lines() {
    tr -d '\r' 2> /dev/null < "${2:-$Q_LOG}" | grep -aE -- "^# $1( |\$)" || true
}

# debug_exit_code [file]: the code of the last "# debug-exit <code> <path>" line in <file> (default the log), unless a
# "# end" or "# exit" line follows it (then that write did not end QEMU); nothing if there is none.
debug_exit_code() {
    awk '/^# debug-exit [0-9]+ / { code = $3; next } /^# (end|exit) / { code = "" }
        END { print code }' "${1:-$Q_LOG}" 2> /dev/null
}

# program_status <name> [file]: the status of the last "# exit <status> <path>" in <file> (default the log) whose
# path ends in <name>: the kernel writes that line when a process ends through syscall 9. The whole rest of the
# line is the path (a long file name may hold spaces), matched like the "# end" line of track_program.
# Returns 1 if there is none.
program_status() {
    awk -v name="$1" 'match($0, /^# exit -?[0-9]+ /) {
            a = substr($0, RLENGTH + 1); sub(/^[^ ]*\//, "", a)
            if (a == name) { split($0, f, " "); status = f[3]; found = 1 }
        }
        END { if (!found) exit 1; print status }' "${2:-$Q_LOG}" 2> /dev/null
}

# run_program <command line> [seconds]: type the command at the shell and wait for the "# end" of its program
# (the first word, matched on the last component of the path in the line). Q_STATUS gets its exit status and
# Q_RUN_LOG the log lines from the command on. The caller waited for wait_shell before.
run_program() {
    start_program "$1"
    end_program "${2:-60}"
}

# start_program <command line>: type the command at the shell; remember how many "# end" lines the program has
# written, how many times the shell was ready and where the log stands (end_program, wait_shell and wait_ready
# count from there).
start_program() {
    local base
    base="${1%% *}"
    track_program "${base##*/}"
    type_line "$1"
}

# track_program <name>: the first half of start_program without typing, for a command typed key by key.
track_program() {
    Q_PROGRAM="$1"
    Q_END_ERE="^# end ([^ ]*/)?${Q_PROGRAM//./[.]}\$"
    Q_ENDS=$(log_count "$Q_END_ERE")
    Q_SHELLS=$(log_count '^# ready shell$')
    Q_START=$(wc -l < "$Q_LOG")
}

# end_program [seconds] [n]: the program's n-th "# end" line since start_program (default 1; a program that starts
# another copy of itself ends more than once). Q_STATUS gets the last exit status and Q_RUN_LOG the log lines
# since start_program.
end_program() {
    local rc=0
    wait_log "$Q_END_ERE" "${1:-60}" $((Q_ENDS + ${2:-1})) || rc=1
    run_log
    Q_STATUS=
    if [ $rc -eq 0 ]; then Q_STATUS=$(program_status "$Q_PROGRAM" "$Q_RUN_LOG") || Q_STATUS=; fi
    return $rc
}

# run_log: Q_RUN_LOG = the log lines since start_program, as they are now.
run_log() {
    Q_RUN_LOG="$Q_OUT/run.log"
    tail -n +$((Q_START + 1)) "$Q_LOG" > "$Q_RUN_LOG"
}

# heap_table_save: with the guest stopped, put the kernel heap table (one byte per block, 0 = free) in
# $Q_OUT/heap-entries.dump. Where the table is and how long, the kernel says itself: the global
# kernel_heap_table (build/kernel.map) holds a pointer to the entries and their number, and the kernel maps
# its memory 1:1, so the pointer is also the physical address the monitor wants.
heap_table_save() {
    local symbol entries total
    symbol=$(awk '$2 == "kernel_heap_table" && $1 ~ /^0x/ { print $1; exit }' build/kernel.map)
    [ -n "$symbol" ] || { echo "  kernel_heap_table is not in build/kernel.map" >&2; return 1; }
    rm -f "$Q_OUT/heap-table.dump" "$Q_OUT/heap-entries.dump"
    qemu_cmd "pmemsave $symbol 8 \"$Q_OUT/heap-table.dump\""
    wait_file "$Q_OUT/heap-table.dump" 8 || return 1
    read -r entries total < <(od -An -v -tu4 -w8 "$Q_OUT/heap-table.dump")
    [ "${entries:-0}" -gt 0 ] && [ "${total:-0}" -gt 0 ] ||
        { echo "  the kernel's heap table is empty (entries ${entries:-?}, total ${total:-?})" >&2; return 1; }
    # A table that describes more blocks than the machine has memory, or sits past it, is not the heap table.
    [ "$total" -le $((QEMU_RAM_MIB * 256)) ] && [ "$entries" -lt $((QEMU_RAM_MIB * 1048576)) ] ||
        { echo "  kernel_heap_table says $total entries at $entries: more than $QEMU_RAM_MIB MiB of RAM" >&2; return 1; }
    qemu_cmd "pmemsave $entries $total \"$Q_OUT/heap-entries.dump\""
    wait_file "$Q_OUT/heap-entries.dump" "$total"
}

# heap_free_blocks: print the number of free blocks in the kernel heap, read with the guest stopped until two reads
# agree: the end of a process or a print may be halfway through a block.
heap_free_blocks() {
    local i n last=
    for ((i = 0; i < 20; i++)); do
        qemu_cmd "stop"
        heap_table_save || { qemu_cmd "cont"; return 1; }
        qemu_cmd "cont"
        n=$(LC_ALL=C tr -d '\001-\377' < "$Q_OUT/heap-entries.dump" | wc -c)
        if [ "$n" = "$last" ]; then
            echo "$n"
            return 0
        fi
        last=$n
        sleep 0.3
    done
    return 1
}

# wait_ready <who> <n> [seconds]: <who>'s n-th "# ready <who>" since start_program (earlier runs of the same program
# don't count). The shell waits for its program: there is no prompt to wait for.
wait_ready() {
    local before
    before=$(head -n "${Q_START:-0}" "$Q_LOG" 2> /dev/null | grep -acE -- "^# ready $1\$") || :
    wait_log "^# ready $1\$" "${3:-30}" $((${before:-0} + $2))
}

# screen_dump <file>: the VGA page, 4000 raw bytes, character then attribute for each of the 80 x 25 cells.
screen_dump() {
    screen_snapshot
    [ "$(wc -c < "$Q_OUT/vga.bin" 2> /dev/null)" = 4000 ] && cp "$Q_OUT/vga.bin" "$1"
}

vga_row() {
    vga_to_text "$1" | sed -n "$(($2 + 1))p"
}

vga_cells() {
    od -An -v -tx1 -w2 -j $((($2 * 80 + $3) * 2)) -N $(($4 * 2)) "$1" | awk '{ printf "%s%s ", $1, $2 } END { print "" }' | sed 's/ $//'
}

vga_expect() {
    local text="$2" i out=
    for ((i = 0; i < ${#text}; i++)); do out+=$(printf '%02x%s ' "'${text:i:1}" "$1"); done
    echo "${out% }"
}

vga_changed() {
    cmp -l "$1" "$2" | awk 'BEGIN { last = -1 } { c = int(($1 - 1) / 2); if (c != last) { print c; last = c } }' || true
}

# tap_verdict <file>: prints what is wrong with the TAP lines in <file> and returns 1, or returns 0. Results
# are numbered 1.. in each program run, and a run ends with its plan "1..n", n the number of results and not
# 0 (a program that checked nothing proves nothing). A "not ok" is always a problem.
tap_verdict() {
    local out
    [ -f "$1" ] || { echo "    no log $1"; return 1; }
    out=$(awk '
        function bad(msg) { print "    " msg; n_bad++ }
        /^(not )?ok [0-9]+( |$)/ {
            n++; num = ($1 == "not") ? $3 : $2
            if (num != n) bad("result " n " is numbered " num ": " $0)
            if ($1 == "not") bad($0)
            next
        }
        /^1\.\.[0-9]+$/ {
            plans++; m = substr($0, 4) + 0
            if (m != n) bad("plan " $0 " after " n " results")
            else if (n == 0) bad("plan 1..0: no checks ran")
            n = 0
            next
        }
        END {
            if (n) bad(n " results without a plan (the program ended early?)")
            if (!plans) bad("no plan")
            exit n_bad ? 1 : 0
        }' "$1" 2> /dev/null) && return 0
    [ -n "$out" ] && echo "$out"
    return 1
}

# tap_result <ok|not ok> <description>: one TAP result line. The checks of a test are numbered from 1; a "#" in the
# description is escaped, as it would start a comment.
tap_result() {
    local ok="$1" what="$2" hash='#' escaped='\#'
    Q_CHECKS=$((Q_CHECKS + 1))
    what="${what//$hash/$escaped}"
    if [ "$ok" = ok ]; then
        echo "ok $Q_CHECKS $what"
    else
        echo "not ok $Q_CHECKS $what"
        failures=$((failures + 1))
    fi
}

# check_failed <description>: a check that failed before it could look at anything (QEMU did not start, a wait ran out).
check_failed() {
    tap_result "not ok" "$1"
}

# tap_check <label> [file]: one check on the program's own TAP lines. What is wrong is shown as "# " lines.
tap_check() {
    local out
    if out=$(tap_verdict "${2:-${Q_RUN_LOG:-$Q_LOG}}"); then
        tap_result ok "$1"
    else
        tap_result "not ok" "$1"
        echo "$out" | sed 's/^ */# /'
    fi
}

# check_that <description> <command>...: ok if the command succeeds.
check_that() {
    local what="$1"
    shift
    if "$@"; then tap_result ok "$what"; else tap_result "not ok" "$what"; fi
}

# type_text <text>: type <text> without Enter (a tab character is the Tab key).
type_text() {
    local s="$1" i c key
    for ((i = 0; i < ${#s}; i++)); do
        c="${s:i:1}"
        case "$c" in
            ' ') key=spc ;;
            $'\t') key=tab ;;
            '.') key=dot ;;
            '/') key=slash ;;
            '-') key=minus ;;
            ':') key=shift-semicolon ;;
            ';') key=semicolon ;;
            '=') key=equal ;;
            '$') key=shift-4 ;;
            '&') key=shift-7 ;;
            [A-Z]) key="shift-${c,,}" ;;
            *)   key="$c" ;;
        esac
        qemu_cmd "sendkey $key"
        sleep 0.1
    done
}

type_line() {
    type_text "$1"
    qemu_cmd "sendkey ret"
}

qemu_stop() {
    local rc=0
    screen_snapshot
    rm -f "$Q_OUT/screen.ppm"
    qemu_cmd "screendump \"$Q_OUT/screen.ppm\""
    wait_file "$Q_OUT/screen.ppm" 1 || true
    qemu_cmd "quit"
    exec 3>&-
    wait "$Q_PID" || rc=$?
    Q_PID=
    rm -rf "$Q_TMP"
    if [ "$rc" -ne 0 ]; then
        echo "  QEMU failed or timed out (exit $rc), see $Q_OUT/monitor.log"
        check_failed "QEMU quit cleanly (exit $rc), see $Q_OUT/monitor.log"
        return 1
    fi
    [ -f "$Q_OUT/screen.txt" ] || { check_failed "QEMU gave a screen dump, see $Q_OUT/monitor.log"; return 1; }
    qemu_kvm_ok
}

# Under KVM, fail a QEMU that didn't say it runs with KVM.
qemu_kvm_ok() {
    if [ "${RORTHOX_ACCEL:-}" = kvm ] && ! grep -aq 'kvm support: enabled' "$Q_OUT/monitor.log"; then
        check_failed "QEMU ran with KVM (no \"kvm support: enabled\" in $Q_OUT/monitor.log)"
        return 1
    fi
    return 0
}

# qemu_wait_exit <seconds>: wait for QEMU to end on its own. A guest that writes the exit device ends QEMU with
# status (code << 1) | 1, and the kernel logs "# debug-exit <code> <path>" first. QEMU's own errors (a bad
# option, a timeout, a signal) end it with other statuses, but guest status 0 gives 1, the status of a start-up
# error too, so the status counts only next to a matching log line.
qemu_wait_exit() {
    local deadline=$((SECONDS + $1)) rc=0 code
    Q_GUEST_STATUS=
    while qemu_running && ((SECONDS < deadline)); do sleep 0.2; done
    if qemu_running; then
        check_failed "QEMU ended by itself within $1 s"
        return 1
    fi
    wait "$Q_PID" || rc=$?
    Q_PID=
    exec 3>&-
    rm -rf "$Q_TMP"
    # The last "# debug-exit" line counts only if the guest didn't carry on after it: a later "# end" or "# exit"
    # line means that write did not end QEMU. Other lines after it (the shell, say) are allowed.
    code=$(debug_exit_code "$Q_LOG")
    if [ $((rc % 2)) -ne 1 ] || [ -z "$code" ] || [ $(((rc - 1) / 2)) -ne "$code" ]; then
        check_failed "QEMU ended through the exit device (status $rc, last \"# debug-exit\": ${code:-none})"
        return 1
    fi
    Q_GUEST_STATUS=$code
    qemu_kvm_ok
}

check() {
    local what="$1" file="$2" text="$3" mode="${4:-present}" opts=-qF found
    [ "$mode" = line ] && { opts=-qxF; mode=present; }   # "line": the whole line must match
    if grep $opts -- "$text" "$file" 2> /dev/null; then found=1; else found=0; fi
    if { [ "$mode" = present ] && [ $found = 1 ]; } || { [ "$mode" = absent ] && [ $found = 0 ]; }; then
        tap_result ok "$what"
    else
        tap_result "not ok" "$what"
    fi
}

# tap_end <name>: the plan, then the verdict; exits 1 if a check failed.
tap_end() {
    echo "1..$Q_CHECKS"
    if [ "$failures" -ne 0 ]; then
        echo "# $1: $failures of $Q_CHECKS checks failed" >&2
        exit 1
    fi
    echo "# $1: all $Q_CHECKS checks passed"
}

finish() {
    echo "# $1: screen"
    if [ -f "$Q_OUT/screen.txt" ]; then sed 's/^/# | /' "$Q_OUT/screen.txt"; else echo "# (none)"; fi
    tap_end "$1"
}

# Host checks: a C file of scripts/tests/host built together with the kernel's own sources and run on the host.
# A test script calls host_begin first (it sets OUT, the test's output directory) and ends with host_end.
#   host_begin <name> [file...]   OUT = <test root>/<name>; stops unless 'make all' built bin/os.bin, the config
#                                 header and the files listed; clears the last run's host-*, *.txt and *.log;
#                                 remembers the hash of bin/os.bin
#   host_build <name> [<cc flag>...] -- <source>...
#                                 compile $OUT/host-<name> (log host-<name>-build.log) with the flags every host
#                                 check has (-O0 unless HOST_OPT) and the caller's; shows why it failed
#   host_run <name> [<argument>...]
#                                 run it (HOST_TIMEOUT seconds, default 600; ASAN_OPTIONS from HOST_ASAN_OPTIONS, default
#                                 detect_leaks=0): output in host-<name>.log, exit status
#                                 in host-<name>-status.txt, both also in HOST_LOG and HOST_STATUS
#   host_check <name> [<cc flag>...] -- <source>... [-- <argument>...]
#                                 host_build, host_run and one check that it built and exited with status 0
#   host_cases <what> <noun> <case>...
#                                 one check per case: HOST_LOG has "  <case>: <n> <noun>, 0 failed" with n >= 1
#   check_image_unchanged         one check: bin/os.bin has the hash host_begin saw
#   host_end                      check_image_unchanged, then the verdict; exits 1 if a check failed
# HOST_ASAN and HOST_UBSAN are the sanitizer flags, HOST_BASE_FILES the sources nearly every FAT check needs
# (allocator stand-in, path parser, VFS, byte streamer, string and memory helpers).
HOST_CC="${HOST_CC:-cc}"
HOST_OPT="${HOST_OPT:--O0}"
HOST_ASAN="-fsanitize=address"
HOST_UBSAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
HOST_BASE_FILES=(scripts/tests/host/kalloc.c kernel/fs/pparser.c kernel/fs/file.c kernel/disk/streamer.c
                 kernel/string/string.c kernel/memory/memory.c)

host_begin() {
    local name="$1" f
    shift
    HOST_NAME="$name"
    OUT="${RORTHOX_TEST_ROOT:-build/tests}/$name"
    for f in bin/os.bin build/config/rorthox-config.h "$@"; do
        [ -f "$f" ] || { echo "$name: $f not found, run 'make all' first" >&2; exit 1; }
    done
    mkdir -p "$OUT"
    rm -f "$OUT"/host-* "$OUT"/*.txt "$OUT"/*.log
    hash_before=$(sha256sum bin/os.bin | cut -d' ' -f1)
}

host_build() {
    local name="$1" flags=()
    shift
    while [ $# -gt 0 ] && [ "$1" != -- ]; do flags+=("$1"); shift; done
    shift
    if "$HOST_CC" -std=gnu99 -g "$HOST_OPT" -fno-builtin -no-pie -fno-pie -w ${flags[@]+"${flags[@]}"} \
            -I kernel -I "kernel/arch/$RORTHOX_ARCH" -I "kernel/arch/$RORTHOX_ARCH/task" -I kernel/arch/x86 -I "kernel/arch/$RORTHOX_ARCH/include" -I include -I build/config -I scripts/tests/host "$@" -o "$OUT/host-$name" > "$OUT/host-$name-build.log" 2>&1; then
        return 0
    fi
    echo "  host build of $name failed, see $OUT/host-$name-build.log"
    head -n 10 "$OUT/host-$name-build.log" | sed 's/^/  /' || true
    return 1
}

host_run() {
    local name="$1" status="not built"
    shift
    HOST_LOG="$OUT/host-$name.log"
    if [ -x "$OUT/host-$name" ]; then
        if ASAN_OPTIONS="${HOST_ASAN_OPTIONS:-detect_leaks=0}" UBSAN_OPTIONS=print_stacktrace=1 \
                timeout "${HOST_TIMEOUT:-600}" "$OUT/host-$name" "$@" > "$HOST_LOG" 2>&1; then status=0; else status=$?; fi
        grep -v '^  ok ' "$HOST_LOG" | head -n 60 | sed 's/^/  /' || true
    fi
    echo "exit=$status" > "$OUT/host-$name-status.txt"
    HOST_STATUS=$status
}

host_check() {
    local name="$1" build=("$1") seps=0
    shift
    while [ $# -gt 0 ]; do
        if [ "$1" = -- ]; then
            [ $seps -eq 1 ] && { shift; break; }
            seps=1
        fi
        build+=("$1")
        shift
    done
    host_build "${build[@]}" || true
    host_run "$name" "$@"
    check "host $name built and exited with status 0" "$OUT/host-$name-status.txt" "exit=0" line
}

host_cases() {
    local what="$1" noun="$2" c
    shift 2
    for c in "$@"; do
        check_that "$what: $c" grep -qsE "^  $c: [1-9][0-9]* $noun, 0 failed\$" "$HOST_LOG"
    done
}

check_image_unchanged() {
    [ "$(sha256sum bin/os.bin | cut -d' ' -f1)" = "$hash_before" ] && echo unchanged > "$OUT/image.txt" || echo changed > "$OUT/image.txt"
    check "bin/os.bin not changed by the test" "$OUT/image.txt" "unchanged" line
}

host_end() {
    check_image_unchanged
    tap_end "$HOST_NAME"
}
