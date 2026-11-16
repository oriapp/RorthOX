# Helpers for tests that boot RorthOX in a headless QEMU and drive it through the QEMU monitor.
# Source this file from a bash test script, then:
#
#   qemu_start <image> <outdir>   boot <image>; the kernel's debugcon output goes to <outdir>/debugcon.log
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
    rm -f "$Q_OUT/debugcon.log" "$Q_OUT/screen.txt" "$Q_OUT/screen.ppm" "$Q_OUT/vga.bin" "$Q_OUT/monitor.log"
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
        -debugcon "file:$Q_OUT/debugcon.log" -serial none -monitor stdio \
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
    if [ "${RORTHOX_ACCEL:-}" = kvm ] && ! grep -aq 'kvm support: enabled' "$Q_OUT/monitor.log"; then
        echo "  FAIL QEMU did not run with KVM (no \"kvm support: enabled\" in $Q_OUT/monitor.log)"
        failures=$((failures + 1))
        return 1
    fi
    return 0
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
