# Helpers for tests that boot RorthOX in a headless QEMU and drive it through the QEMU monitor.
# Source this file from a bash test script, then:
#
#   qemu_start <image> <outdir>   boot <image>; the debug log (debugcon, port 0xE9) goes to $Q_LOG = <outdir>/debugcon.log,
#                                 and the exit device (isa-debug-exit) is there, so a program can end QEMU
#   wait_screen <text> <seconds>  poll the VGA text screen until <text> shows up (returns 1 on timeout)
#   wait_screen_lines <seconds> <condition>...
#                                 poll until one screen snapshot meets every condition (returns 1 on timeout):
#                                   line:<text>    a whole row is exactly <text>
#                                   prompt:<text>  a whole row is <text> or "> <text>" (the shell's prompt can
#                                                  land in front of a program's line)
#                                   regex:<ere>    a whole row matches the extended regular expression <ere>
#   type_line <text>              type <text> and Enter on the PS/2 keyboard
#   qemu_cmd <monitor command>    send any QEMU monitor command
#   screen_snapshot               refresh <outdir>/screen.txt from guest memory
#   qemu_stop                     save screen.txt and screen.ppm, quit QEMU (returns 1 if QEMU failed or timed out)
#   check <description> <file> <text> [present|absent|line]
#                                 one check, printed as ok/FAIL; failures are counted in $failures
#   finish <name>                 print the screen and the result; exits 1 if a check failed
#   qemu_require_tcg              skip the test (exit 77) under KVM, for checks that only hold under TCG
#   host_begin, host_check, host_cases, host_end   host checks (a C file built with kernel sources, run on the host); see the end of this file
#
# Test protocol (README "Testing"): programs and the kernel write whole lines to the debug log, and these
# helpers read them. The log is append-only, so counting lines is sound (a screen row count is not).
#   log_count <ere>               how many log lines match <ere>
#   wait_log <ere> <seconds> [n]  until the log has at least n (default 1) lines matching <ere>; returns 1 at
#                                 once on a kernel panic ($Q_PANIC in the log) or when QEMU is gone
#   wait_shell [seconds]          until the shell prints "# ready shell" after the last run_program (or at all,
#                                 the first time). The shell also says so while a program it started still runs:
#                                 that is not "the program ended", "# end" is (run_program waits for it)
#   run_program <command> [secs]  type <command> at the shell and wait for the program's "# end <path>" line. Sets
#                                 Q_STATUS (its "# exit" status; empty if it wrote none, e.g. after a fault, or if it
#                                 never ended) and
#                                 Q_RUN_LOG (the log lines written during the run). Call wait_shell first.
#   start_program <command>       the first half of run_program, for a program that waits for keys: type <command>
#                                 and note where its log lines start (track_program <name> only notes it, for
#                                 a command typed key by key)
#   end_program [secs] [n]       the second half: wait for the n-th "# end" (default 1) of the program start_program started
#   run_log                       refresh Q_RUN_LOG (the log since start_program) without waiting
#   wait_ready <who> <n> [secs]   until <who> has written its n-th "# ready <who>" (it waits for keys from then on)
#                                 and the shell has printed its prompt after start_program. Read the screen
#                                 only after that: until then the prompt can land inside the program's output
#                                 (and a kernel line follows a program's end, so a screen read needs a program
#                                 that waits for a key after its last marker)
#   screen_dump <file>            the VGA page as 4000 raw bytes (character, attribute) in <file>
#   vga_row <dump> <row>          the characters of one row (trailing blanks cut)
#   vga_cells <dump> <row> <col> <n>   n cells as "ccaa" hex pairs (character, attribute), blank separated
#   vga_expect <attribute> <text> the cells <text> has in one attribute, in the same form (attribute: 2 hex digits)
#   vga_changed <dump> <dump>     the numbers (row * 80 + column) of the cells that differ, one per line
#   program_status <name> [file]  the last "# exit <status> <name>" in <file> (default the log): the only reader
#                                 of that line
#   tap_check <label> [file]      one check: the TAP lines in <file> (default $Q_RUN_LOG, else $Q_LOG) have no
#                                 "not ok", and every run of results ends in a matching plan "1..n" (n >= 1)
#   check_that <description> <command...>   one check that passes when the command succeeds
#   qemu_wait_exit <seconds>      wait for QEMU to end by itself (a program wrote the exit device); sets
#                                 Q_GUEST_STATUS from QEMU's exit status, trusted only when the log's last
#                                 "# debug-exit <code>" line says the same and no "# end" or "# exit" line
#                                 came after it (a QEMU start-up error also exits 1)
#
# qemu_start sets an EXIT trap that stops QEMU. A test that owns more (a debugger, a socket directory)
# sets Q_CLEANUP to the name of a function; the trap calls it after QEMU is stopped.
#
# The screen is read straight from the VGA text buffer at 0xB8000 ("pmemsave"), so tests never depend on
# fixed delays: they wait until the expected text is there, which also works on a slow machine.
# A substring or a count of rows is not proof that something new happened: the typed command's echo
# contains its own arguments, older rows stay on the screen, and while the screen scrolls one row is
# briefly on it twice. Wait for whole rows that only the expected step prints (wait_screen_lines).
#
# Env: QEMU=qemu-system-i386   QEMU_FLAGS="extra flags"   QEMU_TIMEOUT=180 (hard limit per QEMU run, seconds)
#      RORTHOX_ACCEL=tcg|kvm|auto (default tcg) and QEMU_CPU=qemu32: see scripts/qemu-accel.sh. qemu_start
#      adds the accelerator and the CPU itself, and refuses QEMU_FLAGS that choose either. With KVM the
#      first monitor command is "info kvm", and qemu_stop fails a QEMU that didn't say it runs with KVM.
# Needs only qemu-system-i386 and the base system tools (timeout, mkfifo, od, awk, grep, sed).

CONFIG_ENV="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/build/config/rorthox-config.env"
[ -f "$CONFIG_ENV" ] || { echo "missing $CONFIG_ENV; run make all first" >&2; exit 2; }
. "$CONFIG_ENV"
. "$(dirname "${BASH_SOURCE[0]}")/qemu-accel.sh"

QEMU="${QEMU:-qemu-system-i386}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
Q_POLL="${Q_POLL:-0.5}"
failures=0
# The start of the kernel's panic line in the debug log (PANIC in kernel/arch/i686/sys.c). It starts with ESC,
# and no program can write that byte to the log (syscall 26 refuses it, the kernel prints paths with '?').
Q_PANIC=$'\033[1m[PANIC]'

# VGA text memory is (character, attribute) pairs, 80 columns x 25 rows. Keep the characters,
# show anything that isn't printable ASCII as a space, and strip trailing spaces.
vga_to_text() {
    od -An -v -tu1 -w2 "$1" |
        awk '{ printf "%c", ($1 >= 32 && $1 < 127) ? $1 : 32 } NR % 80 == 0 { printf "\n" }' |
        sed 's/ *$//'
}

# rows_without_prompt <screen>: the rows with the shell's prompt taken out. The shell prints "> "
# as soon as it has started a program, so the prompt can land anywhere in that program's output:
# in front of a row, inside it (printf writes a character at a time) or at its end (">", as the
# trailing blank is stripped). One prompt at most lands in a row, and a typed command line like
# "blank.elf after" never becomes the program's own line "after".
rows_without_prompt() {
    awk '{ if (!sub(/> /, "")) sub(/>$/, "") } 1' "$1"
}
# has_row <screen> <text>: one of those rows is <text>.
has_row() {
    awk -v t="$2" '{ if (!sub(/> /, "")) sub(/>$/, "") } $0 == t { f = 1 } END { exit !f }' "$1"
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
    rm -f "$Q_LOG" "$Q_OUT/screen.txt" "$Q_OUT/screen.ppm" "$Q_OUT/vga.bin" "$Q_OUT/monitor.log"
    # QEMU reads monitor commands from a named pipe, so this script can send them one at a time.
    Q_TMP="$(mktemp -d)"
    mkfifo "$Q_TMP/monitor"
    # Open the pipe both ways first: QEMU's "<" then opens at once instead of waiting for a writer,
    # so a TERM before Q_PID is set can't leave that shell blocked forever (QEMU then ends at
    # QEMU_TIMEOUT). QEMU doesn't get this descriptor.
    exec 3<> "$Q_TMP/monitor"
    timeout "$QEMU_TIMEOUT" "$QEMU" -m "$QEMU_RAM_MIB" -display none -no-reboot \
        -accel "$Q_ACCEL" -cpu "${QEMU_CPU:-qemu32}" \
        -drive "file=$Q_IMAGE,format=raw,index=0,media=disk" \
        -debugcon "file:$Q_LOG" -serial none -monitor stdio \
        ${Q_EXIT_DEVICE[@]+"${Q_EXIT_DEVICE[@]}"} \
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

# program_status <name> [file]: the status of the last "# exit <status> <argv0>" in <file> (default the log) whose
# argv0 ends in <name>.
# Returns 1 if there is none.
program_status() {
    awk -v name="$1" '$1 == "#" && $2 == "exit" && $3 ~ /^-?[0-9]+$/ {
            a = $4; sub(/^.*\//, "", a)
            if (a == name) { status = $3; found = 1 }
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

# heap_free_blocks: print the number of free blocks in the kernel heap. The table (one byte per block, 0 = free) is
# read through the monitor with the guest stopped, until two reads agree: the end of a process or a print may be
# halfway through a block. The table's address and size are in the kernel's own config header.
heap_free_blocks() {
    local table_address table_bytes i n last=
    table_address=$(awk '$1 == "#define" && $2 == "RORTHOX_HEAP_TABLE_ADDRESS" { print $3 }' kernel/config.h)
    table_bytes=$(awk '$1 == "#define" { v[$2] = $3 } END { print v["RORTHOX_HEAP_SIZE_BYTES"] / v["RORTHOX_HEAP_BLOCK_SIZE"] }' kernel/config.h)
    [ -n "$table_address" ] && [ "${table_bytes:-0}" -gt 0 ] || { echo "  no heap table in kernel/config.h" >&2; return 1; }
    for ((i = 0; i < 20; i++)); do
        rm -f "$Q_OUT/heap.bin"
        qemu_cmd "stop"
        qemu_cmd "pmemsave $table_address $table_bytes \"$Q_OUT/heap.bin\""
        qemu_cmd "cont"
        wait_file "$Q_OUT/heap.bin" "$table_bytes" || return 1
        n=$(LC_ALL=C tr -d '\001-\377' < "$Q_OUT/heap.bin" | wc -c)
        if [ "$n" = "$last" ]; then
            echo "$n"
            return 0
        fi
        last=$n
        sleep 0.3
    done
    return 1
}

# wait_ready <who> <n> [seconds]: <who>'s n-th "# ready <who>", and the shell's prompt after start_program.
wait_ready() {
    wait_log "^# ready $1\$" "${3:-30}" "$2" && wait_shell "${3:-30}"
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

tap_check() {
    local out
    if out=$(tap_verdict "${2:-${Q_RUN_LOG:-$Q_LOG}}"); then
        echo "  ok   $1"
    else
        echo "  FAIL $1"
        echo "$out"
        failures=$((failures + 1))
    fi
}

# check_that <description> <command>...: ok if the command succeeds.
check_that() {
    local what="$1"
    shift
    if "$@"; then
        echo "  ok   $what"
    else
        echo "  FAIL $what"
        failures=$((failures + 1))
    fi
}

# screen_lines_match <file> <condition>...: 0 if <file> meets every condition (see wait_screen_lines),
# 1 if not, 2 for an unknown condition or an empty text (which would match any blank row).
screen_lines_match() {
    local file="$1" cond arg
    shift
    # Check every condition before looking at the screen: a bad one must fail at once, not after
    # the good ones before it have matched.
    for cond in "$@"; do
        case "$cond" in
            line:?* | prompt:?* | regex:?*) ;;
            line: | prompt: | regex:) echo "  empty screen condition \"$cond\"" >&2; return 2 ;;
            *) echo "  unknown screen condition \"$cond\"" >&2; return 2 ;;
        esac
    done
    [ -f "$file" ] || return 1
    for cond in "$@"; do
        arg="${cond#*:}"
        case "$cond" in
            line:*)   grep -qxF -- "$arg" "$file" || return 1 ;;
            prompt:*) grep -qxF -e "$arg" -e "> $arg" "$file" || return 1 ;;
            regex:*)  grep -qxE -- "$arg" "$file" || return 1 ;;
        esac
    done
    return 0
}

# wait_screen_lines <seconds> <condition>...: every try checks all conditions on one snapshot.
wait_screen_lines() {
    local limit="$1" deadline=$((SECONDS + $1)) status
    shift
    while ((SECONDS < deadline)); do
        if ! qemu_running; then
            echo "  QEMU is not running, stopped waiting for: $*"
            return 1
        fi
        screen_snapshot
        if screen_lines_match "$Q_OUT/screen.txt" "$@"; then status=0; else status=$?; fi
        if [ "$status" -eq 0 ]; then
            echo "  on screen after ${SECONDS} s: $*"
            return 0
        fi
        if [ "$status" -eq 2 ]; then return 1; fi
        sleep "$Q_POLL"
    done
    echo "  gave up after $limit s waiting for: $*"
    return 1
}

type_line() {
    local s="$1" i c key
    for ((i = 0; i < ${#s}; i++)); do
        c="${s:i:1}"
        case "$c" in
            ' ') key=spc ;;
            '.') key=dot ;;
            '/') key=slash ;;
            '-') key=minus ;;
            ':') key=shift-semicolon ;;
            *)   key="$c" ;;
        esac
        qemu_cmd "sendkey $key"
        sleep 0.1
    done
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
        failures=$((failures + 1))
        return 1
    fi
    [ -f "$Q_OUT/screen.txt" ] || { echo "  no screen dump, see $Q_OUT/monitor.log"; failures=$((failures + 1)); return 1; }
    qemu_kvm_ok
}

# Under KVM, fail a QEMU that didn't say it runs with KVM.
qemu_kvm_ok() {
    if [ "${RORTHOX_ACCEL:-}" = kvm ] && ! grep -aq 'kvm support: enabled' "$Q_OUT/monitor.log"; then
        echo "  FAIL QEMU did not run with KVM (no \"kvm support: enabled\" in $Q_OUT/monitor.log)"
        failures=$((failures + 1))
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
        echo "  QEMU did not end after $1 s"
        failures=$((failures + 1))
        return 1
    fi
    wait "$Q_PID" || rc=$?
    Q_PID=
    exec 3>&-
    rm -rf "$Q_TMP"
    # The last "# debug-exit" line counts only if the guest didn't carry on after it: a later "# end" or "# exit"
    # line means that write did not end QEMU. Other lines after it (the shell, say) are allowed.
    code=$(awk '/^# debug-exit [0-9]+ / { code = $3; next } /^# (end|exit) / { code = "" }
        END { print code }' "$Q_LOG" 2> /dev/null)
    if [ $((rc % 2)) -ne 1 ] || [ -z "$code" ] || [ $(((rc - 1) / 2)) -ne "$code" ]; then
        echo "  QEMU ended with status $rc, but not through the exit device (last \"# debug-exit\": ${code:-none})"
        failures=$((failures + 1))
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
        echo "  ok   $what"
    else
        echo "  FAIL $what"
        failures=$((failures + 1))
    fi
}

finish() {
    echo "$1: screen"
    if [ -f "$Q_OUT/screen.txt" ]; then sed 's/^/  | /' "$Q_OUT/screen.txt"; else echo "  (none)"; fi
    if [ "$failures" -ne 0 ]; then
        echo "$1: $failures check(s) failed" >&2
        exit 1
    fi
    echo "$1: all checks passed"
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
            -I kernel -I build/config -I scripts/tests/host "$@" -o "$OUT/host-$name" > "$OUT/host-$name-build.log" 2>&1; then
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
    if [ "$failures" -ne 0 ]; then
        echo "$HOST_NAME: $failures check(s) failed" >&2
        exit 1
    fi
    echo "$HOST_NAME: all checks passed"
}
