#!/usr/bin/env bash
#
# When the kernel heap runs out while it starts a program, the syscall must return an error and
# give back what the failed step allocated, and the system must keep working. Copy bin/os.bin,
# add programs/oomtest to the copy only, and boot it once per case. oomtest.elf leaves an exact
# number of free heap blocks, so one chosen allocation fails while the kernel loads blank.elf
# (a page table in the middle, the second page table, the paging chunk, the ELF object, the ELF
# file, the process). It checks the syscall's result and how many blocks are still taken
# afterwards, and reports both as TAP results. No program may start from the failed syscall, and
# then blank.elf must start from the shell.
# The heap table is kernel memory, so oomtest.elf must not read it. It counts free blocks in copies
# of the table that a debugger writes into the program through QEMU's gdbstub
# (scripts/tests/lib/heap-snapshot.sh). The debugger only answers in oomtest's own task (ring 3, its
# own page directory), and it checks that the heap table is still the last copy when oomtest makes
# the syscall. Every copy must be acknowledged, so a case can't pass without the debugger.
# oomtest writes "# ready oomtest" before each key it waits for. The first comes once the shell is
# back at its own key request (its prompt printed, nothing more to allocate) and oomtest owns the
# keyboard: the heap gets nearly full only then, with the debugger attached. The second ("armed")
# comes once the free blocks are set up, before the syscall, so it is logged even if the kernel
# dies in the syscall. An "arg..." case writes a third after the failed syscall: the next key must
# still reach oomtest.
# The heap must really run out: for the cases case_site (below) names, the debugger also records the
# one kernel heap allocation that fails in the syscall and the functions it was called from
# (lib/heap_snapshot.py), and that must be the allocation the case is about, not a refusal before
# the heap is asked.
# The QEMU part runs on a separately built copy where only the per-process allocation budget is
# raised to the whole heap (lib/pressure-profile.sh), so the budget never refuses first.
# The script stops after the first failing case. bin/os.bin itself must not change.
#
# Needs python3. Env: BOOT_TIMEOUT=60 (seconds to wait for the shell)   RUN_TIMEOUT=60 (for each step)
#      OOM_CASES="table second ..." (run only these cases, in this order)
#      OOM_SUITE=heap-oom (name used for the output directory and the messages; open-oom.sh
#      runs the open cases through this script)

set -euo pipefail
cd "$(dirname "$0")/../.."
# Skip before building the pressure-profile copy: it must inherit the source's
# optimization choice, not silently test an unoptimized copy of an O2 build.
. ./build/config/rorthox-config.env
. ./scripts/tests/lib/heap-snapshot.sh
require_unoptimized
# The QEMU part runs on the 100 MiB process-budget profile (lib/pressure-profile.sh).
. ./scripts/tests/lib/pressure-profile.sh
pressure_profile heap-oom.sh "$@"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-60}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"
. ./scripts/qemu-lib.sh

SUITE="${OOM_SUITE:-heap-oom}"
# The name becomes a directory: keep it one plain path component.
[[ $SUITE =~ ^[a-z0-9-]+$ ]] || { echo "OOM_SUITE must match ^[a-z0-9-]+\$" >&2; exit 2; }
OUT="${RORTHOX_TEST_ROOT:-build/tests}/$SUITE"
PROGRAM=programs/oomtest/build/oomtest.elf
BLANK_ELF=programs/blank/build/blank.elf
# The later page table first: it is the case that crashed before.
CASES="${OOM_CASES:-table second wrapper elfobject elfdata process}"
# case_site <case>: the kernel function the failing heap allocation was made in (the first caller
# outside the heap), and for argv the caller it ran under. Under TCG,
# recording it slows the syscall's other allocations down (lib/heap-snapshot.sh); one case that
# fails after the whole page directory is set up (argv) is recorded, the others like it (table,
# wrapper, arg1-arg3) are not.
# case_from <case>: for a recorded case that fails late, the kernel function from which on the
# failure is watched. Watched from the syscall on, building the page directory first (1024
# allocations) ran slow enough that a busy host missed the waits below.
case_site() {
    case "$1" in
        second)    echo paging_new_4gb ;;                       # the second page table
        elfobject | elfdata) echo elf_load ;;                   # the ELF object, the file buffer
        process)   echo process_load_for_slot_with_arguments ;;
        openroot)  echo pathparser_create_root ;;
        openpart)  echo pathparser_get_path_part ;;
        opennode)  echo pathparser_parse_path_part ;;
        openfat)   echo fat16_open_core ;;
        openitem)  echo fat16_new_fat_item_for_directory_item ;;
        openclone) echo fat_16_clone_directory_item ;;
        openvfs)   echo file_new_descriptor ;;
        argv)      echo process_zalloc_user process_inject_arguments ;;   # site, then the caller it runs under
    esac
}
case_from() {
    case "$1" in
        # Only allocations from process_inject_arguments on are watched: a failure between
        # process_map_memory and the injection would not count. Nothing allocates there today.
        argv) echo process_inject_arguments ;;
    esac
}
mkdir -p "$OUT"

# oomtest.elf works out the block budget from the real size of blank.elf and the blocks of its
# segment memory (D).
[ -f "$PROGRAM" ] || { echo "$SUITE: $PROGRAM not found, run 'make all' first" >&2; exit 1; }
blank_size=$(wc -c < "$BLANK_ELF")
# E, D and H as the comment at the top of programs/oomtest/oomtest.c defines them.
blank_blocks=$(python3 -B scripts/tests/lib/elfblocks.py "$BLANK_ELF") ||
    { echo "$SUITE: cannot read the program headers of $BLANK_ELF" >&2; exit 1; }
echo "  $BLANK_ELF: $blank_size bytes, $blank_blocks"
blank_d=""
blank_h=""
for field in $blank_blocks; do
    case "$field" in
        D=*) blank_d="${field#D=}" ;;
        H=*) blank_h="${field#H=}" ;;
    esac
done
[ -n "$blank_d" ] && [ -n "$blank_h" ] || { echo "$SUITE: bad elfblocks.py output" >&2; exit 1; }
# The counts in oomtest.c assume the stack and the task still fit in the hole fclose leaves.
[ "$blank_h" -le 2 ] ||
    { echo "$SUITE: $BLANK_ELF puts $blank_h blocks in the parsed path's hole; oomtest.c counts need H <= 2" >&2; exit 1; }
[ "$QEMU_RAM_MIB" -ge 128 ] || { echo "$SUITE: needs QEMU_RAM_MIB >= 128 (is $QEMU_RAM_MIB)" >&2; exit 1; }

echo "$SUITE: kernel symbols for the debugger"
heap_snapshot_setup "$OUT" || { echo "$SUITE: setup failed (kernel symbols or heap settings)" >&2; exit 1; }

image_hash() { sha256sum bin/os.bin | cut -d' ' -f1; }
hash_before=$(image_hash)
cp bin/os.bin "$OUT/$SUITE.bin"
mcopy -i "$OUT/$SUITE.bin" "$PROGRAM" ::

# marker <n>: until oomtest's n-th "# ready oomtest" or its end (a setup failure ends it before
# the next marker); succeeds only for the marker itself.
marker() {
    wait_log "^# (ready oomtest|end ([^ ]*/)?oomtest[.]elf)\$" "$RUN_TIMEOUT" "$1" &&
        [ "$(log_count '^# ready oomtest$')" -ge "$1" ]
}

# run_case <case>: one fresh boot. Adds to $failures.
run_case() {
    local name="$1" dir="$OUT/$1" returned=0 site from armed=0 oom_status=
    site=$(case_site "$name")
    from=$(case_from "$name")
    mkdir -p "$dir"
    echo "$SUITE: case $name (blank.elf is $blank_size bytes, $blank_d blocks of segment memory)"
    QEMU_FLAGS="$HEAP_QEMU_FLAGS" qemu_start "$OUT/$SUITE.bin" "$dir"
    heap_snapshot_trap
    if wait_shell "$BOOT_TIMEOUT"; then
        start_program "oomtest.elf $name $blank_size $blank_d"
        # The heap gets nearly full only after a key, once the shell is back at its own key request
        # with oomtest owning the keyboard, and the heap debugger is attached. One syscall is checked
        # against the last copy.
        if wait_ready oomtest 1 "$RUN_TIMEOUT" &&
            heap_snapshot_attach "$PROGRAM" "$dir" 1 ${site:+sites} $from; then
            qemu_cmd "sendkey g"
            # "armed": the free blocks are set up; it waits for a second key before the syscall.
            if marker 2; then
                armed=1
                qemu_cmd "sendkey r"
                # An "arg..." case waits for one more key after the syscall (a third "# ready oomtest"):
                # the failed launch must leave the keyboard with oomtest. The other cases end at once,
                # which marker 3 reports as no third marker.
                if marker 3; then
                    heap_snapshot_detached "$RUN_TIMEOUT" && qemu_cmd "sendkey k"
                fi
            fi
        fi
        if end_program "$RUN_TIMEOUT"; then
            returned=1
            oom_status="$Q_STATUS"
            tap_check "$name: the syscall's result and the blocks it kept are as expected"
            heap_snapshot_detached "$RUN_TIMEOUT" || true
            # The shell has the keyboard again and starts a program: nothing the failed syscall left
            # behind is in the way.
            run_program "blank.elf" "$RUN_TIMEOUT" || true
        fi
    fi
    if [ "$returned" = 0 ]; then
        check_failed "$SUITE: $name returned (an allocation-path crash or hang otherwise)"
    fi
    qemu_stop || true
    heap_snapshot_wait "$dir"

    check_that "$name: oomtest reached \"armed\" (the free blocks are set up)" test "$armed" = 1
    check_that "$name: oomtest ended with status 0" test "$oom_status" = 0
    # The only blank.elf that ends in the whole boot is the one the shell started afterwards: the failed
    # syscall started no program of its own.
    check_that "$name: the failed syscall started no program (one blank.elf ended, the shell's)" \
        test "$(log_count '^# end ([^ ]*/)?blank[.]elf$')" = 1
    check "$name: no kernel panic (debug log)" "$Q_LOG" "$Q_PANIC" absent
    check_that "$name: blank.elf started from the shell afterwards (status 0)" test "${Q_STATUS:-}" = 0
    heap_snapshot_checks "$name: " "$dir"
    if [ -n "$site" ]; then
        sed 's/^/  heap: /' "$dir/heap-sites.txt" 2> /dev/null || true
        heap_snapshot_site "$name: " "$dir" $site
        [ -z "$from" ] || heap_snapshot_from "$name: " "$dir" "$from"
    fi
}

for name in $CASES; do
    run_case "$name"
    if [ "$failures" -ne 0 ]; then
        echo "$SUITE: stopping after the first failing case ($name)"
        break
    fi
done

hash_after=$(image_hash)
[ "$hash_before" = "$hash_after" ] && echo "unchanged" > "$OUT/image.txt" || echo "changed" > "$OUT/image.txt"
check "bin/os.bin not changed by the test"  "$OUT/image.txt"  "unchanged" line
pressure_profile_checks "$OUT"
finish "$SUITE"
