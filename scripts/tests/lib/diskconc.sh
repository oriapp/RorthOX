# Helpers that disk-concurrency.sh and disk-slow-io.sh share: the kernel's counters of the disk wait, the
# notes and exit lines of programs/diskconc, and one case (a command typed at the shell, waited for). Source it
# after qemu-lib.sh and kernel-symbols.sh.
#
# Globals the caller sets: OUT (the test's directory), ATA_ADDR (address of the kernel's ata_test_counts, a test
# build's struct of uint32_t: wakes, direct, then waits, ready, yields), RUN_TIMEOUT. step keeps alive, BIGS and
# c_mark, and reads MARK. The script sets alive=1 and BIGS=0 before the first step.

# ata_counts [<words>]: the first <words> (default 2: wakes, direct) counters read from guest memory, "-1" for each
# word if the read failed.
ata_counts() {
    local n="${1:-2}" i out=""
    rm -f "$Q_OUT/ata.bin"
    qemu_cmd "pmemsave $ATA_ADDR $((n * 4)) \"$Q_OUT/ata.bin\""
    if wait_file "$Q_OUT/ata.bin" $((n * 4)); then
        od -An -v -tu4 -w$((n * 4)) "$Q_OUT/ata.bin" | tr -s ' ' | sed 's/^ //'
        return
    fi
    for i in $(seq "$n"); do out="$out -1"; done
    echo "${out# }"
}
# delta <word> <counters before> <counters after>: the growth of one counter (1 = wakes, 2 = direct, ...) in one
# step, -1 if a read failed.
delta() { local a b; a=$(echo "$2" | cut -d' ' -f"$1"); b=$(echo "$3" | cut -d' ' -f"$1"); [ "${a:--1}" -ge 0 ] && [ "${b:--1}" -ge 0 ] && echo $((b - a)) || echo -1; }
# note <log> <regex>: the value (last word) of the first note line that matches, nothing if none.
note() { tr -d '\r' < "$1" | grep -aE -- "^# $2 [0-9]+\$" | head -n 1 | awk '{ print $NF }'; }
# exits <log> <count> <faults>: the log holds exactly that many "# exit" lines, all with status 0, and that many faults.
exits() {
    local n bad f
    n=$(kernel_lines exit "$1" | grep -c . || true)
    bad=$(kernel_lines exit "$1" | grep -vc '^# exit 0 ' || true)
    f=$(kernel_lines fault "$1" | grep -c . || true)
    [ "$n" = "$2" ] && [ "$bad" = 0 ] && [ "$f" = "$3" ]
}

# step <tag> <programs ended> <command>: run the command at the shell, wait until that many diskconc.elf have ended
# (a case starts others), and, for a command that starts big.elf or mid.elf, until that has ended too. Log in <tag>.log.
# With MARK set (a regex): once the log has a line that matches, the kernel counters are read into c_mark.
step() {
    local tag="$1" ends="$2" command="$3"
    [ "$alive" = 1 ] || return 1
    wait_shell "$RUN_TIMEOUT" || { alive=0; return 1; }
    start_program "$command"
    if [ -n "${MARK:-}" ]; then wait_log "$MARK" "$RUN_TIMEOUT" && c_mark=$(ata_counts) || alive=0; fi
    end_program "$RUN_TIMEOUT" "$ends" || alive=0
    if [ "$alive" = 1 ] && [[ "$command" == *big.elf* || "$command" == *mid.elf* ]]; then
        BIGS=$((BIGS + 1))
        wait_log '^# end ([^ ]*/)?(big|mid)[.]elf$' "$RUN_TIMEOUT" "$BIGS" || alive=0
        run_log
    fi
    cp "$Q_RUN_LOG" "$OUT/$tag.log"
    [ "$alive" = 1 ]
}
