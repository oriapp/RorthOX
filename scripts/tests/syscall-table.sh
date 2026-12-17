#!/usr/bin/env bash
# Validate the syscall table, its emitted ABI numbers and malformed-table refusal, and that a
# handler must match its row.
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
OUT=${RORTHOX_TEST_ROOT:-build/tests}/syscall-table
. ./scripts/tests/lib/config-fixture.sh
rm -rf "$OUT"
mkdir -p "$OUT"

run_gen() {
    python3 scripts/gen-syscalls.py --table "$OUT/table.tbl" --no-lock --out "$OUT/headers" --profiles all,test > "$OUT/gen.log" 2>&1
}
valid() { run_gen; }
refused() {
    local rc=0
    run_gen || rc=$?
    [ "$rc" -eq 1 ] && grep -qE 'syscalls\.tbl:[0-9]+:' "$OUT/gen.log"
}
# A distinct tree copy exercises the real Makefile's dependency on the table.
make_refused() {
    build_tree_copy "$OUT/copy"
    cp "$OUT/table.tbl" "$OUT/copy/include/rorthox/syscalls.tbl"
    if make -s -C "$OUT/copy" build/config/rorthox-config.h > "$OUT/make.log" 2>&1; then
        return 1
    fi
    grep -q 'syscalls.tbl:' "$OUT/make.log" &&
        [ ! -e "$OUT/copy/build/config/rorthox-config.h" ]
}
# Replace one complete row in an isolated table; check gen-syscalls.py, not its diagnostic wording.
mutate() {
    local case_name="$1"
    python3 - "$case_name" "$OUT/table.tbl" <<'PY'
import pathlib, sys
name, path = sys.argv[1:]
text = pathlib.Path('include/rorthox/syscalls.tbl').read_text()
rows = text.splitlines(keepends=True)
indices = [i for i, row in enumerate(rows) if row.startswith('14 ') or row.startswith('15 ')]
a, b = indices
if name == 'reorder':
    rows[a], rows[b] = rows[b], rows[a]
elif name == 'swap-numbers':
    rows[a] = rows[a].replace('14 ', '15 ', 1)
    rows[b] = rows[b].replace('15 ', '14 ', 1)
elif name == 'duplicate-number':
    rows[b] = rows[b].replace('15 ', '14 ', 1)
elif name == 'gap':
    rows[b] = rows[b].replace('15 ', '29 ', 1)
elif name == 'duplicate-name':
    rows[b] = rows[b].replace('file_write', 'file_read', 1)
elif name == 'uppercase-name':
    rows[b] = rows[b].replace('file_write', 'FILE_READ', 1)
elif name == 'vector-name':
    rows[b] = rows[b].replace('file_write', 'vector', 1)
elif name == 'count-name':
    rows[b] = rows[b].replace('file_write', 'count', 1)
elif name == 'indented-row':
    rows = [('  ' + row if row.startswith('27 ') else row) for row in rows]
elif name == 'stray-description':
    rows.insert(a + 1, '    misplaced description\n')
elif name == 'duplicate-function':
    rows[b] = rows[b].replace('rorthox_write', 'rorthox_read', 1)
elif name == 'unknown-profile':
    rows[b] = rows[b].replace(' all ', ' strange ', 1)
elif name == 'seven-arguments':
    rows[b] = rows[b].replace('unsigned int count)', 'unsigned int count, int x, int y, int z, int w)', 1)
elif name == 'unmarked-pointer':
    rows[b] = rows[b].replace('const void __user *buffer', 'const void *buffer', 1)
elif name == 'scalar-user':
    rows[b] = rows[b].replace('int fd', 'int __user fd', 1)
elif name == 'uint64-argument':
    rows[b] = rows[b].replace('int fd', 'uint64_t fd', 1)
elif name == 'short-argument':
    rows[b] = rows[b].replace('int fd', 'short fd', 1)
elif name == 'struct-argument':
    rows[b] = rows[b].replace('int fd', 'struct record fd', 1)
elif name == 'long-long-result':
    rows[b] = rows[b].replace('int (', 'long long (', 1)
elif name == 'duplicated-row':
    rows.insert(b, rows[a])
else:
    raise SystemExit('unknown case: ' + name)
pathlib.Path(path).write_text(''.join(rows))
PY
}

cp include/rorthox/syscalls.tbl "$OUT/table.tbl"
check_that 'valid table writes both number headers' valid
cat > "$OUT/oracle.py" <<'PY'
import pathlib, sys
root = pathlib.Path(sys.argv[1])
table = pathlib.Path(sys.argv[2] if len(sys.argv) > 2 else 'include/rorthox/syscalls.tbl').read_text().splitlines()
expected = {(fields[1].upper(), fields[0]) for row in table if row and row[0].isdigit()
            if len(fields := row.split()) >= 5}
# Existing numbers are an ABI. New rows may only append after this frozen prefix.
frozen = '''
0 sum
1 print
2 getkey
3 putchar
4 malloc
5 free
6 process_load_start
7 invoke_system_command
8 get_program_arguments
9 exit
10 printc
11 terminal_move_cursor
12 sleep
13 file_open
14 file_read
15 file_write
16 file_seek
17 file_stat
18 file_close
19 get_ticks
20 unlink
21 rename
22 mkdir
23 rmdir
24 readdir
25 open_long
26 debug_write
27 debug_exit
'''
pinned = {('SYSCALL_' + name.upper(), nr) for nr, name in
          (line.split() for line in frozen.splitlines() if line)}
assert pinned <= {('SYSCALL_' + name, nr) for name, nr in expected}
for ext, directive in (('h', '#define'), ('inc', '%define')):
    lines = (root / ('rorthox-syscalls.' + ext)).read_text().splitlines()
    assert len(lines) == len(expected) + 1
    entries = [line.split() for line in lines]
    assert all(row[0] == directive for row in entries)
    assert {(row[1][8:], row[2]) for row in entries[:-1]} == expected
    assert entries[-1] == [directive, 'SYSCALL_COUNT', str(len(expected))]
    assert pinned <= {(row[1], row[2]) for row in entries[:-1]}
PY
check_that 'C and NASM emit each pinned number and the count' python3 "$OUT/oracle.py" "$OUT/headers"
cp "$OUT/headers/rorthox-syscalls.h" "$OUT/expected.h"
cp "$OUT/headers/rorthox-syscalls.inc" "$OUT/expected.inc"
mutate reorder
check_that 'row order does not change the emitted numbers' bash -c 'python3 scripts/gen-syscalls.py --table "$1/table.tbl" --no-lock --out "$1/headers" --profiles all,test && cmp "$1/expected.h" "$1/headers/rorthox-syscalls.h" && cmp "$1/expected.inc" "$1/headers/rorthox-syscalls.inc"' _ "$OUT"
mutate swap-numbers
check_that 'renumbering an existing syscall fails the ABI oracle' bash -c 'python3 scripts/gen-syscalls.py --table "$1/table.tbl" --no-lock --out "$1/headers" --profiles all,test && ! python3 "$1/oracle.py" "$1/headers" "$1/table.tbl" > "$1/oracle-refusal.log" 2>&1' _ "$OUT"
cp include/rorthox/syscalls.tbl "$OUT/table.tbl"
# The next number after the last row of the table.
next_number=$(awk '$1 ~ /^[0-9]+$/ { n = $1 } END { print n + 1 }' include/rorthox/syscalls.tbl)
printf '%s  future_call  none - int (void)\n    appended entry\n' "$next_number" >> "$OUT/table.tbl"
check_that 'a new row after the frozen ABI is permitted' bash -c 'python3 scripts/gen-syscalls.py --table "$1/table.tbl" --no-lock --out "$1/headers" --profiles all,test && python3 "$1/oracle.py" "$1/headers" "$1/table.tbl"' _ "$OUT"
# Retired numbers remain in the ABI, but a retired user function must not be callable.
printf '%s  retired  none rorthox_retired int (void)\n    retired entry\n' "$next_number" > "$OUT/retired-row"
cat include/rorthox/syscalls.tbl "$OUT/retired-row" > "$OUT/table.tbl"
check_that 'a retired row has no user declaration or stub' bash -c '
    python3 scripts/gen-syscalls.py --table "$1/table.tbl" --no-lock --out "$1/headers" --profiles all,test &&
    ! grep -q rorthox_retired "$1/headers/rorthox-syscalls-user.h" &&
    ! grep -q rorthox_retired "$1/headers/rorthox-syscalls.asm"' _ "$OUT"
check_release_stubs() {
    python3 scripts/gen-syscalls.py --table "$OUT/table.tbl" --no-lock --out "$OUT/headers" --profiles all,test || return 1
    sed -n 's/^global \([^:]*\):function$/\1/p' "$OUT/headers/rorthox-syscalls.asm" | sort > "$OUT/all-stubs.txt"
    python3 scripts/gen-syscalls.py --table "$OUT/table.tbl" --no-lock --out "$OUT/headers" --profiles all || return 1
    sed -n 's/^global \([^:]*\):function$/\1/p' "$OUT/headers/rorthox-syscalls.asm" | sort > "$OUT/release-stubs.txt"
    awk '$3 == "test" && $4 != "-" { print $4 }' "$OUT/table.tbl" | sort > "$OUT/test-stubs.txt"
    [ -s "$OUT/all-stubs.txt" ] && [ -s "$OUT/test-stubs.txt" ] &&
        diff -u "$OUT/test-stubs.txt" <(comm -23 "$OUT/all-stubs.txt" "$OUT/release-stubs.txt") &&
        diff -u "$OUT/release-stubs.txt" <(comm -23 "$OUT/all-stubs.txt" "$OUT/test-stubs.txt")
}
check_that 'release profile omits exactly the test-only syscall stubs' check_release_stubs
for case_name in duplicate-number gap duplicate-name uppercase-name vector-name count-name indented-row stray-description duplicate-function unknown-profile seven-arguments unmarked-pointer scalar-user uint64-argument short-argument struct-argument long-long-result duplicated-row; do
    mutate "$case_name"
    check_that "invalid table refused: $case_name" refused
done
check_that 'a duplicated table row stops make before writing the header' make_refused

# A handler is written against the kernel header gen-syscalls.py writes from the table: a
# SYSCALL_DEFINEn whose argument count or one of whose types differs from its row must not compile.
# The probe row belongs to this test, so changes to real rows don't touch it.
cp include/rorthox/syscalls.tbl "$OUT/probe.tbl"
probe_nr=$(awk '/^[0-9]/ { n = $1 } END { print n + 1 }' "$OUT/probe.tbl")
printf '%s  probe_call  all - int (int fd, void __user *buffer, unsigned int count)\n    test row\n' \
    "$probe_nr" >> "$OUT/probe.tbl"
printf '%s  probe_six  all - int (int a, int b, unsigned int c, uint32_t d, size_t e, void __user *f)\n    test row\n' \
    "$((probe_nr + 1))" >> "$OUT/probe.tbl"
python3 scripts/gen-syscalls.py --table "$OUT/probe.tbl" --no-lock --out "$OUT/kernel" --profiles all,test > "$OUT/kernel.log" 2>&1
handler_compiles() {
    printf '#include "isr80h/syscall.h"\n%s\n' "$1" > "$OUT/handler.c"
    i686-elf-gcc -std=gnu99 -ffreestanding -Wall -Werror -I "$OUT/kernel" -I build/config -I kernel \
        -c "$OUT/handler.c" -o "$OUT/handler.o" > "$OUT/handler.log" 2>&1
}
handler_refused() { ! handler_compiles "$1"; }
check_that 'a handler that matches its row compiles' handler_compiles \
    'SYSCALL_DEFINE3(probe_call, int, fd, struct user_ptr, buffer, unsigned int, count) { return 0; }'
check_that 'a handler with one argument fewer than its row is refused' handler_refused \
    'SYSCALL_DEFINE2(probe_call, int, fd, struct user_ptr, buffer) { return 0; }'
check_that 'a handler that takes a user pointer as a plain word is refused' handler_refused \
    'SYSCALL_DEFINE3(probe_call, int, fd, uint32_t, buffer, unsigned int, count) { return 0; }'
check_that 'a handler of a six-argument row compiles' handler_compiles \
    'SYSCALL_DEFINE6(probe_six, int, a, int, b, unsigned int, c, uint32_t, d, size_t, e, struct user_ptr, f) { return 0; }'
# The user stubs for rows of 0 to 6 arguments (every register path of the template) assemble.
stubs_assemble() {
    local n i args
    mkdir -p "$OUT/stubs"
    : > "$OUT/stubs.tbl"
    for ((n = 0; n <= 6; n++)); do
        args=
        for ((i = 0; i < n; i++)); do args="${args:+$args, }int a$i"; done
        printf '%s  stub%s  all user_stub%s int (%s)\n' "$n" "$n" "$n" "${args:-void}" >> "$OUT/stubs.tbl"
    done
    python3 scripts/gen-syscalls.py --table "$OUT/stubs.tbl" --no-lock --out "$OUT/stubs" --profiles all,test > "$OUT/stubs.log" 2>&1 &&
        nasm -f elf32 -I "$OUT/stubs/" -I build/config/ "$OUT/stubs/rorthox-syscalls.asm" -o "$OUT/stubs/stubs.o" \
            >> "$OUT/stubs.log" 2>&1 &&
        [ "$(i686-elf-nm -g --defined-only "$OUT/stubs/stubs.o" | grep -c ' user_stub[0-6]$')" = 7 ]
}
check_that 'user stubs of 0 to 6 arguments assemble' stubs_assemble
# Check the linked library's exported function symbols, not implementation text.
check_user_symbols() {
    i686-elf-nm -P -g --defined-only programs/stdlib/stdlib.elf > "$OUT/symbols"
    i686-elf-readelf -Ws programs/stdlib/stdlib.elf > "$OUT/symbol-types"
    awk '$1 ~ /^[0-9]+$/ && $3 != "none" && $4 != "-" { print $4 }' "${1:-include/rorthox/syscalls.tbl}" > "$OUT/user-functions"
    [ -s "$OUT/user-functions" ] || return 1
    while IFS= read -r function; do
        awk -v name="$function" '$1 == name && $2 ~ /^[TR]$/ { found=1 } END { exit !found }' \
            "$OUT/symbols" &&
        awk -v name="$function" '$4 == "FUNC" && $5 == "GLOBAL" && $8 == name { found=1 } END { exit !found }' \
            "$OUT/symbol-types" || return 1
    done < "$OUT/user-functions"
}
check_docs() {
    python3 scripts/gen-syscalls.py --table include/rorthox/syscalls.tbl \
        --out "$OUT/headers" --profiles all,test --docs "$OUT/expected.md" &&
        cmp -s docs/syscalls.md "$OUT/expected.md"
}
check_that 'user library exports a function for each table user entry' check_user_symbols
printf '0 sum all - int (void)\n' > "$OUT/no-user-functions.tbl"
no_user_symbols() { ! check_user_symbols "$OUT/no-user-functions.tbl"; }
check_that 'symbol check refuses a table without user functions' no_user_symbols
check_that 'committed syscall reference matches the table' check_docs
tap_end syscall-table
