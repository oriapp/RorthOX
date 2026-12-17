#!/usr/bin/env bash
#
# The waits, the result lines and the cleanup hook of scripts/qemu-lib.sh, checked on the host without
# a real QEMU.
#
# wait_screen: the snapshots come from a script, one per try (the last one stays on the screen). It
# must accept the screen that has the text, not an earlier one, and give up with status 1 when the
# text never comes or QEMU is gone.
#
# wait_log, log_count: log files made by the test. A match wins over everything; a count is a count of
# lines; a kernel panic or a QEMU that is gone ends the wait at once; a line that arrives later is
# seen; the limit gives up with status 1.
#
# tap_verdict (what tap_check judges): result lines numbered from 1, each run ending in a plan that
# agrees with them and is not 1..0; "not ok", a gap, a missing plan, a plan that disagrees and a
# missing file are each a problem; notes and a second run in the same log are not.
#
# check, check_that, tap_check and finish print TAP: one "ok <n> <what>" or "not ok <n> <what>" per
# check, counted from 1 in order, then the plan "1..<n>" and the verdict, which is the exit status.
# A program's own TAP lines in the log are never printed with the harness's numbers.
#
# qemu_wait_exit: a stand-in QEMU writes a log and ends with a chosen status. The guest's status
# counts only next to a matching "# debug-exit" line that no "# end" or "# exit" line follows.
#
# Cleanup: qemu_start starts a stand-in for QEMU (sleep). The script then ends normally, fails, or
# gets TERM right after qemu_start. The stand-in and the monitor directory must be gone, Q_CLEANUP
# must have run after QEMU was stopped, and the exit status must be the script's own.

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

OUT="$(realpath -m "${RORTHOX_TEST_ROOT:-build/tests}/screen-waits")"
rm -rf "$OUT"
mkdir -p "$OUT/run"
Q_OUT="$OUT/run"
Q_LOG="$OUT/run/debugcon.log"
Q_LOG_POLL=0.05

# Scripted screens: snapshot number n shows $FRAMES/n; after the last one the screen stays as it is.
# QEMU is "running" while $OUT/qemu-up exists.
qemu_running() { [ -e "$OUT/qemu-up" ]; }
screen_snapshot() {
    local n=$((shown + 1))
    [ -f "$FRAMES/$n" ] || n=$shown
    cp "$FRAMES/$n" "$Q_OUT/screen.txt"
    shown=$n
}
touch "$OUT/qemu-up"

# screen <case> <row>...: add the next screen of <case> (25 rows, missing rows empty).
screen() {
    local d="$OUT/screens/$1" n i
    shift
    mkdir -p "$d"
    n=$(($(ls "$d" | wc -l) + 1))
    { printf '%s\n' "$@"; for ((i = $#; i < 25; i++)); do echo; done; } > "$d/$n"
}

# play <name> <command...>: run a wait. $OUT/<name>.txt gets "status=<exit status> screen=<screen number it
# stopped on> gaveup=<1 if it ran to its limit, which no clock decides>", $OUT/<name>.secs the whole seconds it took, $OUT/<name>.log its output.
play() {
    local name="$1" status start=$SECONDS
    shown=0
    shift
    if "$@" > "$OUT/$name.log" 2>&1; then status=0; else status=$?; fi
    echo "status=$status screen=$shown gaveup=$(grep -c "gave up" "$OUT/$name.log" || true)" > "$OUT/$name.txt"
    echo $((SECONDS - start)) > "$OUT/$name.secs"
}
# on_screens <case> <command...>: play on the screens of <case>.
FRAMES=
on_screens() { FRAMES="$OUT/screens/$1"; shift; "$@"; }

echo "screen-waits: wait_screen"
screen found "typed command"
screen found "typed command" "word half pri"
screen found "typed command" "word half printed" "result: done"
screen found "typed command" "word half printed" "result: done" ">"
screen never "typed command"
play screen-found on_screens found wait_screen "result: done" 60
play screen-never on_screens never wait_screen "result: done" 5
rm -f "$OUT/qemu-up"
play screen-gone  on_screens found wait_screen "result: done" 60
touch "$OUT/qemu-up"

echo "screen-waits: wait_log and log_count"
log() { printf '%s\n' "$@" > "$Q_LOG"; }
# add_later <line>: appends <line> once the wait has looked at the log and missed (its first qemu_running
# call), so the line really arrives while it waits, however slow the host is.
add_later() {
    rm -f "$OUT/polled"
    qemu_running() { : > "$OUT/polled"; [ -e "$OUT/qemu-up" ]; }
    (
        n=0
        while [ ! -e "$OUT/polled" ] && ((n++ < 1200)); do sleep 0.05; done
        echo "$1" >> "$Q_LOG"
    ) &
}
log "# ready shell" "ok 1 x" "ok 2 y"
play log-present      wait_log '^ok 2 y$' 60
play log-count-short  wait_log '^ok [0-9]+ ' 2 3
play log-count-met    wait_log '^ok [0-9]+ ' 60 2
echo "count=$(log_count '^ok [0-9]+ ') none=$(log_count '^never$') anchored=$(log_count 'ok 2')" > "$OUT/counts.txt"
log "# ready shell" "[PANIC] not the real marker"
play log-fake-panic   wait_log '^never$' 2
log "# ready shell" "$Q_PANIC: Reason" "ok 1 x"
play log-panic-first  wait_log '^never$' 60
play log-panic-match  wait_log '^ok 1 x$' 60
rm -f "$OUT/qemu-up"
log "# ready shell"
play log-gone         wait_log '^never$' 60
play log-gone-match   wait_log '^# ready shell$' 60
touch "$OUT/qemu-up"
log "# ready shell"
add_later "ok 9 late"
play log-later        wait_log '^ok 9 late$' 60
wait
play log-timeout      wait_log '^never$' 2
rm -f "$Q_LOG"
play log-nofile       wait_log '^never$' 2
echo "count=$(log_count '^x$')" > "$OUT/counts-nofile.txt"

echo "screen-waits: tap_verdict"
# verdict <name> <log line>...: the result of tap_verdict on a log of these lines.
verdict() {
    local name="$1"
    shift
    printf '%s\n' "$@" > "$OUT/tap-$name.log"
    if tap_verdict "$OUT/tap-$name.log" > "$OUT/tap-$name.out" 2>&1; then echo pass; else echo fail; fi > "$OUT/tap-$name.txt"
}
verdict good        "ok 1 a" "ok 2 b" "1..2"
verdict notes       "# ready x" "ok 1 a" "# argv 1 two" "ok 2 b # a reason" "1..2" "# end 0:/x.elf"
verdict two-runs    "ok 1 a" "1..1" "# end 0:/x.elf" "ok 1 a" "ok 2 b" "1..2"
verdict not-ok      "ok 1 a" "not ok 2 b # why" "1..2"
verdict gap         "ok 1 a" "ok 3 b" "1..2"
verdict repeat      "ok 1 a" "ok 1 b" "1..2"
verdict short-plan  "ok 1 a" "ok 2 b" "1..1"
verdict long-plan   "ok 1 a" "1..2"
verdict no-plan     "ok 1 a" "ok 2 b"
verdict empty-plan  "1..0"
verdict nothing     "# ready shell"
verdict plan-late   "ok 1 a" "1..1" "ok 2 b"
if tap_verdict "$OUT/no-such-log" > "$OUT/tap-nofile.out" 2>&1; then echo pass; else echo fail; fi > "$OUT/tap-nofile.txt"

echo "screen-waits: check, check_that, tap_check and finish print TAP"
cat > "$OUT/tap-child.sh" << 'EOF'
set -euo pipefail
mode="$1"
d="$2"
cd "$3"
. ./scripts/qemu-lib.sh
Q_OUT="$d"
printf 'a\nb\n' > "$d/f"
printf 'ok 1 program one\nok 2 program two\n1..2\n' > "$d/good.log"
printf 'ok 1 program one\n' > "$d/bad.log"
check "present text" "$d/f" "a"
check "has # in it" "$d/f" "b" line
if [ "$mode" = fail ]; then
    check "missing text" "$d/f" "zzz"
    check_failed "ran to its end"
else
    check "absent text" "$d/f" "zzz" absent
fi
check_that "a command" true
tap_check "good log" "$d/good.log"
if [ "$mode" = fail ]; then tap_check "bad log" "$d/bad.log"; fi
echo "reached the end"
finish tapchild
EOF
for mode in pass fail; do
    if bash "$OUT/tap-child.sh" "$mode" "$OUT" "$PWD" > "$OUT/tap-$mode.out" 2> "$OUT/tap-$mode.err"; then status=0; else status=$?; fi
    echo "exit=$status" > "$OUT/tap-$mode-status.txt"
    # The numbers of the result lines, then the plan: 1, 2, ... n and 1..n.
    grep -aE '^(not )?ok [0-9]+ ' "$OUT/tap-$mode.out" | awk '{ print ($1 == "not") ? $3 : $2 }' | tr '\n' ' ' > "$OUT/tap-$mode-numbers.txt"
    grep -aE '^1\.\.[0-9]+$' "$OUT/tap-$mode.out" > "$OUT/tap-$mode-plan.txt" || true
    grep -a -c '^ok 1 program one' "$OUT/tap-$mode.out" > "$OUT/tap-$mode-copied.txt" || true
done

echo "screen-waits: qemu_wait_exit"
cat > "$OUT/wait-child.sh" << 'EOF'
set -euo pipefail
d="$1"
cd "$2"
. ./scripts/qemu-lib.sh
QEMU="$d/fake-qemu"
RORTHOX_ACCEL=tcg
unset RORTHOX_ACCEL_REASON
# Below runs/: the runner only looks for KVM in the monitor logs outside it (this stand-in has none).
qemu_start "$d/disk.img" "$d/runs/out"
rc=0
qemu_wait_exit "${WAIT:-20}" || rc=$?
echo "guest=${Q_GUEST_STATUS:-none} rc=$rc"
EOF
cat > "$OUT/fake-qemu" << 'EOF'
#!/usr/bin/env bash
# A stand-in QEMU: writes $FAKE_LOG to the debug log it is given, then ends with $FAKE_RC (or sleeps).
for a in "$@"; do case "$a" in file:*) log="${a#file:}" ;; esac; done
printf '%b' "${FAKE_LOG:-}" > "$log"
if [ -n "${FAKE_SLEEP:-}" ]; then exec sleep "$FAKE_SLEEP"; fi
exit "${FAKE_RC:-0}"
EOF
chmod +x "$OUT/fake-qemu"
: > "$OUT/disk.img"
# exit_case <name> <rc> <log text> [wait seconds]: the stand-in ends with <rc> after writing <log text>.
exit_case() {
    local name="$1"
    FAKE_RC="$2" FAKE_LOG="$3" WAIT="${4:-20}" timeout 60 bash "$OUT/wait-child.sh" "$OUT" "$PWD" > "$OUT/exit-$name.out" 2>&1 || true
}
exit_case guest-3        7 '# ready shell\n# debug-exit 3 0:/t.elf\n'
exit_case guest-0        1 '# debug-exit 0 0:/t.elf\n'
exit_case lines-after    7 '# debug-exit 3 0:/t.elf\n# ready shell\n'
exit_case startup-error  1 ''
exit_case other-code     7 '# debug-exit 5 0:/t.elf\n'
exit_case carried-on     7 '# debug-exit 3 0:/t.elf\n# end 0:/t.elf\n'
exit_case exit-after     7 '# debug-exit 3 0:/t.elf\n# exit 0 t.elf\n'
exit_case last-one-wins  9 '# debug-exit 3 0:/t.elf\n# end 0:/t.elf\n# debug-exit 4 0:/u.elf\n'
exit_case even-status    6 '# debug-exit 3 0:/t.elf\n'
exit_case timeout        124 '# debug-exit 0 0:/t.elf\n'
exit_case no-end         0 ''
FAKE_SLEEP=30 exit_case too-slow 0 '' 1


# The results of the parts above.
check "wait_screen: stops on the screen that has the text"  "$OUT/screen-found.txt"  "status=0 screen=3 gaveup=0" line
check "wait_screen: gives up with status 1 and says what it waited for" "$OUT/screen-never.txt" "status=1 screen=1 gaveup=1" line
check "wait_screen: QEMU gone ends it at once"              "$OUT/screen-gone.txt"   "status=1 screen=0 gaveup=0" line

check "wait_log: a line that is there ends it at once"      "$OUT/log-present.txt"      "status=0 screen=0 gaveup=0" line
check "wait_log: too few lines for the count give up"       "$OUT/log-count-short.txt"  "status=1 screen=0 gaveup=1" line
check "wait_log: enough lines for the count"               "$OUT/log-count-met.txt"    "status=0 screen=0 gaveup=0" line
check "log_count: counts lines, zero for none"             "$OUT/counts.txt"           "count=2 none=0 anchored=1" line
check "log_count: no log file counts zero"                 "$OUT/counts-nofile.txt"    "count=0" line
# Text that only looks like the panic marker doesn't end the wait: it runs to its limit (2 s).
check_that "wait_log: only the kernel's panic marker is a panic" test "$(cat "$OUT/log-fake-panic.secs")" -ge 2
check "wait_log: a panic ends it at once"                  "$OUT/log-panic-first.txt"  "status=1 screen=0 gaveup=0" line
check "wait_log: a match wins over a panic"                "$OUT/log-panic-match.txt"  "status=0 screen=0 gaveup=0" line
check "wait_log: QEMU gone ends it at once"                "$OUT/log-gone.txt"         "status=1 screen=0 gaveup=0" line
check "wait_log: a match wins over QEMU being gone"        "$OUT/log-gone-match.txt"   "status=0 screen=0 gaveup=0" line
check "wait_log: a line that arrives later is seen"        "$OUT/log-later.txt"        "status=0 screen=0 gaveup=0" line
check "wait_log: the limit gives up with status 1"         "$OUT/log-timeout.txt"      "status=1 screen=0 gaveup=1" line
check "wait_log: no log file gives up too"                 "$OUT/log-nofile.txt"       "status=1 screen=0 gaveup=1" line

for v in good notes two-runs; do check "tap_verdict: $v is fine" "$OUT/tap-$v.txt" pass line; done
for v in not-ok gap repeat short-plan long-plan no-plan empty-plan nothing plan-late nofile; do
    check "tap_verdict: $v is a problem" "$OUT/tap-$v.txt" fail line
done
check "tap_verdict: says which result is not ok"           "$OUT/tap-not-ok.out"       "not ok 2 b # why"

check "finish, all ok: exit status 0"                      "$OUT/tap-pass-status.txt"  "exit=0" line
check "finish, all ok: results numbered 1..5"              "$OUT/tap-pass-numbers.txt" "1 2 3 4 5 " line
check "finish, all ok: the plan says 1..5"                 "$OUT/tap-pass-plan.txt"    "1..5" line
check "check: a result line is \"ok <n> <what>\""          "$OUT/tap-pass.out"         "ok 1 present text" line
check "check: a # in the text is escaped"                  "$OUT/tap-pass.out"         'ok 2 has \# in it' line
check "tap_check: counted like any other check"            "$OUT/tap-pass.out"         "ok 5 good log" line
check "tap_check: the program's own numbers are not printed" "$OUT/tap-pass-copied.txt" "0" line
check "finish, all ok: no failure line"                    "$OUT/tap-pass.out"         "not ok" absent
check "finish, a check failed: exit status 1"              "$OUT/tap-fail-status.txt"  "exit=1" line
check "finish, a failure: results numbered 1..7"           "$OUT/tap-fail-numbers.txt" "1 2 3 4 5 6 7 " line
check "finish, a failure: the plan says 1..7"              "$OUT/tap-fail-plan.txt"    "1..7" line
check "check: a failed check is \"not ok <n> <what>\""     "$OUT/tap-fail.out"         "not ok 3 missing text" line
check "check_failed: a failed check without a file"        "$OUT/tap-fail.out"         "not ok 4 ran to its end" line
check "tap_check: a bad log is not ok, and why follows as # lines" "$OUT/tap-fail.out"  "not ok 7 bad log" line
check_that "tap_check: ... the reason follows as a comment" awk '/^not ok 7 bad log$/ { f = 1; next } f { exit !/^# / }' "$OUT/tap-fail.out"
check "a script's own output stays outside the numbers"    "$OUT/tap-fail.out"         "reached the end" line

check "qemu_wait_exit: guest status 3 comes back"          "$OUT/exit-guest-3.out"     "guest=3 rc=0" line
check "qemu_wait_exit: guest status 0 (QEMU status 1) comes back" "$OUT/exit-guest-0.out" "guest=0 rc=0" line
check "qemu_wait_exit: lines after the exit line are fine" "$OUT/exit-lines-after.out" "guest=3 rc=0" line
check "qemu_wait_exit: status 1 and no exit line is a start-up error" "$OUT/exit-startup-error.out" "guest=none rc=1" line
check_that "qemu_wait_exit: ... a failed check, not a status" grep -q '^not ok 1 ' "$OUT/exit-startup-error.out"
check "qemu_wait_exit: another status than the log's is refused" "$OUT/exit-other-code.out" "guest=none rc=1" line
check "qemu_wait_exit: a guest that carried on after the line is refused" "$OUT/exit-carried-on.out" "guest=none rc=1" line
check "qemu_wait_exit: ... also after an exit line"        "$OUT/exit-exit-after.out"  "guest=none rc=1" line
check "qemu_wait_exit: the last exit line counts"          "$OUT/exit-last-one-wins.out" "guest=4 rc=0" line
check "qemu_wait_exit: an even status (a signal, a timeout) is refused" "$OUT/exit-even-status.out" "guest=none rc=1" line
check "qemu_wait_exit: QEMU's timeout status is refused"   "$OUT/exit-timeout.out"      "guest=none rc=1" line
check "qemu_wait_exit: status 0 and no exit line is refused" "$OUT/exit-no-end.out" "guest=none rc=1" line
check_that "qemu_wait_exit: a QEMU that does not end is a failed check" grep -q '^not ok 1 ' "$OUT/exit-too-slow.out"
check "qemu_wait_exit: ... with status 1"                  "$OUT/exit-too-slow.out"    "guest=none rc=1" line

echo "screen-waits: cleanup hook"
cat > "$OUT/child.sh" << 'EOF'
set -euo pipefail
mode="$1"
d="$2"
cd "$3"
. ./scripts/qemu-lib.sh
QEMU="$d/qemu"
# The stand-in can't answer "info kvm": TCG, and its monitor.log below runs/ (the runner checks
# the others for KVM in a KVM run).
RORTHOX_ACCEL=tcg
unset RORTHOX_ACCEL_REASON
hook() {
    local alive=no p
    for p in $(cat "$d/pids" 2> /dev/null); do kill -0 "$p" 2> /dev/null && alive=yes; done
    echo "hook: qemu alive=$alive" > "$d/hook.txt"
    [ -e "$Q_TMP" ] && echo "hook: monitor dir left" >> "$d/hook.txt"
    return 1   # a failing hook must not change the exit status
}
started() {
    local i
    for ((i = 0; i < 600; i++)); do [ -s "$d/pids" ] && return 0; sleep 0.1; done
    echo "the stand-in did not start" >&2
    exit 9
}
[ "$mode" = default ] || Q_CLEANUP=hook
case "$mode" in
    term-now|term-running) trap 'exit 1' TERM INT ;;
    term-launch) trap 'exit 1' TERM INT; QEMU_TIMEOUT=2; export TMPDIR="$d/tmp" ;;
esac
qemu_start "$d/disk.img" "$d/runs/out"
case "$mode" in
    term-now|term-launch) kill -TERM $$ ;;
    term-running) started; kill -TERM $$ ;;
    error)        started; false ;;
    *)            started; echo "$Q_TMP" > "$d/monitor-dir"; exit 3 ;;
esac
sleep 30
exit 8
EOF
# term-launch: TERM between starting QEMU in the background and Q_PID=$!, through a copy of
# qemu-lib.sh with a kill there. Neither the exit trap nor Q_PID is set yet: QEMU must still start
# and end at QEMU_TIMEOUT (2 s), and no shell may stay blocked opening the monitor pipe.
for mode in normal default error term-running term-now term-launch; do
    d="$OUT/hook-$mode"
    mkdir -p "$d"
    : > "$d/disk.img"
    printf '#!/usr/bin/env bash\necho $$ >> "%s/pids"\nexec sleep 7391\n' "$d" > "$d/qemu"
    chmod +x "$d/qemu"
    repo="$PWD"
    if [ "$mode" = term-launch ]; then
        repo="$d/repo"
        mkdir -p "$repo/scripts" "$d/tmp"
        ln -sfn "$PWD/build" "$repo/build"
        sed 's/^    Q_PID=\$!$/    kill -TERM $$; Q_PID=$!/' scripts/qemu-lib.sh > "$repo/scripts/qemu-lib.sh"
        grep -qF 'kill -TERM $$; Q_PID=' "$repo/scripts/qemu-lib.sh" || echo "no kill put in" > "$d/inject.txt"
        cp scripts/qemu-accel.sh "$repo/scripts/"
    fi
    # timeout leads a process group of its own: what is left of this child afterwards is in group
    # $child, and only that group is counted and stopped (never another run's child).
    timeout 120 bash "$OUT/child.sh" "$mode" "$d" "$repo" > "$d/child.log" 2>&1 &
    child=$!
    if wait "$child"; then
        status=0
    else
        status=$?
    fi
    if [ "$mode" = term-launch ]; then
        for ((i = 0; i < 300; i++)); do
            # Read the pid list once: it may be written between two reads of it.
            started_pids=$(cat "$d/pids" 2> /dev/null || true)
            alive=0
            for p in $started_pids; do kill -0 "$p" 2> /dev/null && alive=1; done
            [ -n "$started_pids" ] && [ "$alive" = 0 ] && break
            sleep 0.1
        done
        echo "blocked=$(pgrep -g "$child" -f "$OUT/child.sh" | wc -l)" > "$d/blocked.txt"
        pkill -g "$child" -f "$OUT/child.sh" || :
    fi
    left=0
    for p in $(cat "$d/pids" 2> /dev/null); do
        if kill -0 "$p" 2> /dev/null; then left=$((left + 1)); kill "$p" 2> /dev/null || :; fi
    done
    { echo "exit=$status"; echo "left=$left"; echo "started=$(cat "$d/pids" 2> /dev/null | wc -w)"; } > "$d/result.txt"
    if [ -s "$d/monitor-dir" ] && [ -e "$(cat "$d/monitor-dir")" ]; then echo "monitor dir left" >> "$d/result.txt"; fi
    sed "s|^|  $mode: |" "$d/result.txt" "$d/child.log" "$d/hook.txt" 2> /dev/null || true
done
for mode in normal default error term-running term-now term-launch; do
    r="$OUT/hook-$mode/result.txt"
    check "$mode: no stand-in QEMU left" "$r" "left=0" line
done
check "term-launch: the kill is in the lib copy"     "$OUT/hook-term-launch/inject.txt"  "no kill" absent
check "term-launch: exits through the TERM trap"     "$OUT/hook-term-launch/result.txt"  "exit=1" line
check "term-launch: QEMU still started"              "$OUT/hook-term-launch/result.txt"  "started=1" line
check "term-launch: no shell blocked on the pipe"    "$OUT/hook-term-launch/blocked.txt" "blocked=0" line
for mode in normal error term-running term-now; do
    h="$OUT/hook-$mode/hook.txt"
    check "$mode: hook ran after QEMU was stopped" "$h" "hook: qemu alive=no" line
    check "$mode: monitor directory removed"       "$h" "hook: monitor dir left" absent
done
check "normal: QEMU was running"                 "$OUT/hook-normal/result.txt"       "started=1" line
check "normal: exit status kept"                 "$OUT/hook-normal/result.txt"       "exit=3" line
check "default: exit status kept"                "$OUT/hook-default/result.txt"      "exit=3" line
check "default: monitor directory removed"       "$OUT/hook-default/result.txt"      "monitor dir left" absent
check "default: no hook runs"                    "$OUT/hook-default/hook.txt"        "hook" absent
check "error: exits like set -e"                 "$OUT/hook-error/result.txt"        "exit=1" line
check "term-running: QEMU was running"           "$OUT/hook-term-running/result.txt" "started=1" line
check "term-running: exits through the TERM trap" "$OUT/hook-term-running/result.txt" "exit=1" line
check "term-now: exits through the TERM trap"    "$OUT/hook-term-now/result.txt"     "exit=1" line


# The verdict is not taken from tap_end's exit status alone (that is one of the things checked above), and
# tap_end ends its own shell, so it runs in a subshell.
( tap_end screen-waits ) || exit 1
[ "$failures" -eq 0 ]
