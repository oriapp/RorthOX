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
# The Kconfig options the table's rows name (all on, as in the test build); bash -c cases read it too.
export OPTIONS=$(awk '$1 ~ /^[0-9]+$/ && $3 != "all" && $3 != "none" { print $3 }' include/rorthox/syscalls.tbl | sort -u | paste -sd, -)

run_gen() {
    python3 scripts/gen-syscalls.py --arch i686 --table "$OUT/table.tbl" --no-lock --out "$OUT/headers" --options "$OPTIONS" --enabled "$OPTIONS" > "$OUT/gen.log" 2>&1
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
    # one past the last row, so the row moves and leaves a hole at 15
    last = max(int(row.split()[0]) for row in rows if row[:1].isdigit())
    rows[b] = rows[b].replace('15 ', '%d ' % (last + 1), 1)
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
elif name == 'long-long-argument':
    rows[b] = rows[b].replace('int fd', 'long long fd', 1)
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
            if len(fields := row.split()) >= 6}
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
    # The set of all promise categories (syscall 30) shares the C header; check_categories checks it.
    lines = [line for line in lines if not line.startswith('#define RORTHOX_PLEDGE_ALL ')]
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
check_that 'row order does not change the emitted numbers' bash -c 'python3 scripts/gen-syscalls.py --arch i686 --table "$1/table.tbl" --no-lock --out "$1/headers" --options "$OPTIONS" --enabled "$OPTIONS" && cmp "$1/expected.h" "$1/headers/rorthox-syscalls.h" && cmp "$1/expected.inc" "$1/headers/rorthox-syscalls.inc"' _ "$OUT"
mutate swap-numbers
check_that 'renumbering an existing syscall fails the ABI oracle' bash -c 'python3 scripts/gen-syscalls.py --arch i686 --table "$1/table.tbl" --no-lock --out "$1/headers" --options "$OPTIONS" --enabled "$OPTIONS" && ! python3 "$1/oracle.py" "$1/headers" "$1/table.tbl" > "$1/oracle-refusal.log" 2>&1' _ "$OUT"
cp include/rorthox/syscalls.tbl "$OUT/table.tbl"
# The next number after the last row of the table.
next_number=$(awk '$1 ~ /^[0-9]+$/ { n = $1 } END { print n + 1 }' include/rorthox/syscalls.tbl)
printf '%s  future_call  none stdio - int (void)\n    appended entry\n' "$next_number" >> "$OUT/table.tbl"
check_that 'a new row after the frozen ABI is permitted' bash -c 'python3 scripts/gen-syscalls.py --arch i686 --table "$1/table.tbl" --no-lock --out "$1/headers" --options "$OPTIONS" --enabled "$OPTIONS" && python3 "$1/oracle.py" "$1/headers" "$1/table.tbl"' _ "$OUT"
# Retired numbers remain in the ABI, but a retired user function must not be callable.
printf '%s  retired  none stdio rorthox_retired int (void)\n    retired entry\n' "$next_number" > "$OUT/retired-row"
cat include/rorthox/syscalls.tbl "$OUT/retired-row" > "$OUT/table.tbl"
check_that 'a retired row has no user declaration or stub' bash -c '
    python3 scripts/gen-syscalls.py --arch i686 --table "$1/table.tbl" --no-lock --out "$1/headers" --options "$OPTIONS" --enabled "$OPTIONS" &&
    ! grep -q rorthox_retired "$1/headers/rorthox-syscalls-user.h" &&
    ! grep -q rorthox_retired "$1/headers/rorthox-syscalls.asm"' _ "$OUT"
check_release_stubs() {
    python3 scripts/gen-syscalls.py --arch i686 --table "$OUT/table.tbl" --no-lock --out "$OUT/headers" --options "$OPTIONS" --enabled "$OPTIONS" || return 1
    sed -n 's/^global \([^:]*\):function$/\1/p' "$OUT/headers/rorthox-syscalls.asm" | sort > "$OUT/all-stubs.txt"
    python3 scripts/gen-syscalls.py --arch i686 --table "$OUT/table.tbl" --no-lock --out "$OUT/headers" --options "$OPTIONS" || return 1
    sed -n 's/^global \([^:]*\):function$/\1/p' "$OUT/headers/rorthox-syscalls.asm" | sort > "$OUT/release-stubs.txt"
    awk '$1 ~ /^[0-9]+$/ && $3 != "all" && $3 != "none" && $5 != "-" { print $5 }' "$OUT/table.tbl" | sort > "$OUT/test-stubs.txt"
    [ -s "$OUT/all-stubs.txt" ] && [ -s "$OUT/test-stubs.txt" ] &&
        diff -u "$OUT/test-stubs.txt" <(comm -23 "$OUT/all-stubs.txt" "$OUT/release-stubs.txt") &&
        diff -u "$OUT/release-stubs.txt" <(comm -23 "$OUT/all-stubs.txt" "$OUT/test-stubs.txt")
}
check_that 'release profile omits exactly the stubs of option-gated syscalls' check_release_stubs
for case_name in duplicate-number gap duplicate-name uppercase-name vector-name count-name indented-row stray-description duplicate-function unknown-profile seven-arguments unmarked-pointer scalar-user long-long-argument short-argument struct-argument long-long-result duplicated-row; do
    mutate "$case_name"
    check_that "invalid table refused: $case_name" refused
done
check_that 'a duplicated table row stops make before writing the header' make_refused

# A handler is written against the kernel header gen-syscalls.py writes from the table: a
# SYSCALL_DEFINEn whose argument count or one of whose types differs from its row must not compile.
# The probe row belongs to this test, so changes to real rows don't touch it.
cp include/rorthox/syscalls.tbl "$OUT/probe.tbl"
probe_nr=$(awk '/^[0-9]/ { n = $1 } END { print n + 1 }' "$OUT/probe.tbl")
printf '%s  probe_call  all stdio - int (int fd, _Out_writes_bytes_(count) void __user *buffer, unsigned int count)\n    test row\n' \
    "$probe_nr" >> "$OUT/probe.tbl"
printf '%s  probe_six  all stdio - int (int a, int b, unsigned int c, uint32_t d, size_t e, _Addr_ void __user *f)\n    test row\n' \
    "$((probe_nr + 1))" >> "$OUT/probe.tbl"
python3 scripts/gen-syscalls.py --arch i686 --table "$OUT/probe.tbl" --no-lock --out "$OUT/kernel" --options "$OPTIONS" --enabled "$OPTIONS" > "$OUT/kernel.log" 2>&1
handler_compiles() {
    printf '#include "isr80h/syscall.h"\n%s\n' "$1" > "$OUT/handler.c"
    i686-elf-gcc -std=gnu99 -ffreestanding -Wall -Werror -I "$OUT/kernel" -I build/config -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include \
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
        printf '%s  stub%s  all stdio user_stub%s int (%s)\n' "$n" "$n" "$n" "${args:-void}" >> "$OUT/stubs.tbl"
    done
    python3 scripts/gen-syscalls.py --arch i686 --table "$OUT/stubs.tbl" --no-lock --out "$OUT/stubs" --options "$OPTIONS" --enabled "$OPTIONS" > "$OUT/stubs.log" 2>&1 &&
        nasm -f elf32 -I "$OUT/stubs/" -I build/config/ "$OUT/stubs/rorthox-syscalls.asm" -o "$OUT/stubs/stubs.o" \
            >> "$OUT/stubs.log" 2>&1 &&
        [ "$(i686-elf-nm -g --defined-only "$OUT/stubs/stubs.o" | grep -c ' user_stub[0-6]$')" = 7 ]
}
check_that 'user stubs of 0 to 6 arguments assemble' stubs_assemble
# Check the linked library's exported function symbols, not implementation text.
check_user_symbols() {
    i686-elf-nm -P -g --defined-only programs/stdlib/stdlib.elf > "$OUT/symbols"
    i686-elf-readelf -Ws programs/stdlib/stdlib.elf > "$OUT/symbol-types"
    awk '$1 ~ /^[0-9]+$/ && $3 != "none" && $5 != "-" { print $5 }' "${1:-include/rorthox/syscalls.tbl}" > "$OUT/user-functions"
    [ -s "$OUT/user-functions" ] || return 1
    while IFS= read -r function; do
        awk -v name="$function" '$1 == name && $2 ~ /^[TR]$/ { found=1 } END { exit !found }' \
            "$OUT/symbols" &&
        awk -v name="$function" '$4 == "FUNC" && $5 == "GLOBAL" && $8 == name { found=1 } END { exit !found }' \
            "$OUT/symbol-types" || return 1
    done < "$OUT/user-functions"
}
check_docs() {
    python3 scripts/gen-syscalls.py --arch i686 --table include/rorthox/syscalls.tbl \
        --out "$OUT/headers" --options "$OPTIONS" --enabled "$OPTIONS" --docs "$OUT/expected.md" &&
        cmp -s docs/syscalls.md "$OUT/expected.md"
}
check_that 'user library exports a function for each table user entry' check_user_symbols
printf '0 sum all stdio - int (void)\n' > "$OUT/no-user-functions.tbl"
no_user_symbols() { ! check_user_symbols "$OUT/no-user-functions.tbl"; }
check_that 'symbol check refuses a table without user functions' no_user_symbols
check_that 'committed syscall reference matches the table' check_docs

# Argument annotations (_In_z_, _Out_writes_bytes_, _In_range_, ...). Each case adds one row of its own
# to the real table (so the cases don't depend on the real rows), and the generator must refuse the bad
# ones at that row's line. The first two rows are good ones: every annotation in use, accepted.
probe_row() {   # <signature> [<profile>]: the real table and a row probe_ann of that signature at the end
    cp include/rorthox/syscalls.tbl "$OUT/table.tbl"
    printf '%s  probe_ann  %s stdio - int (%s)\n    test row\n' "$next_number" "${2:-all}" "$1" >> "$OUT/table.tbl"
}
probe_accepted() { probe_row "$@" && run_gen; }
probe_refused() {   # exit status 1, the message names the line of the probe row, and no header is written
    local rc=0 line
    probe_row "$@"
    line=$(grep -n "^$next_number " "$OUT/table.tbl" | cut -d: -f1)
    rm -rf "$OUT/headers"
    run_gen || rc=$?
    [ "$rc" -eq 1 ] && grep -q "syscalls\.tbl:$line:" "$OUT/gen.log" && [ ! -e "$OUT/headers" ]
}
check_that 'a row with every kind of annotation is accepted' probe_accepted \
    '_In_z_(24) const char __user *s, _In_reads_or_z_(9) const char __user *t, _In_reads_bytes_(n) const void __user *a, _Out_writes_bytes_(n) void __user *b, _Out_writes_z_(n) char __user *c, unsigned int n'
check_that 'a row with objects, an address and ranges is accepted' probe_accepted \
    '_In_ struct x __user *i, _Out_ struct y __user *o, _Inout_ struct z __user *io, _Addr_ void __user *p, _In_range_(-5, 7) int v, _In_range_(0x10, UINT32_MAX) unsigned int w'
check_that 'a user pointer with no direction is refused' probe_refused 'const void __user *p, unsigned int n'
check_that 'a user pointer with two directions is refused' probe_refused '_In_ _Out_ struct x __user *p'
check_that 'a length that names no parameter is refused' probe_refused '_In_reads_bytes_(nope) const void __user *p, unsigned int n'
check_that 'a length that names a pointer is refused' probe_refused '_In_reads_bytes_(q) const void __user *p, _In_ struct x __user *q'
check_that 'a length that names a signed parameter is refused' probe_refused '_Out_writes_bytes_(n) void __user *p, int n'
check_that 'a range with lo above hi is refused' probe_refused '_In_range_(5, 1) unsigned int v'
check_that 'a range on a pointer is refused' probe_refused '_In_ _In_range_(0, 1) struct x __user *p'
check_that 'an unknown annotation is refused' probe_refused '_Bogus_ int v'
check_that 'a direction on a scalar is refused' probe_refused '_In_ int v'
check_that 'a write through a const pointer is refused' probe_refused '_Out_ const struct x __user *p'
check_that 'a string limit of zero is refused' probe_refused '_In_z_(0) const char __user *s'
check_that 'string buffers of one page are accepted' probe_accepted \
    '_In_z_(4096) const char __user *s, _In_reads_or_z_(4095) const char __user *t'
check_that 'a string limit above one page is refused' probe_refused '_In_z_(4097) const char __user *s'
check_that 'a cut string whose buffer is above one page is refused' probe_refused '_In_reads_or_z_(4096) const char __user *s'
check_that 'a char pointer as one object is refused' probe_refused '_In_ const char __user *s'
# A profile is all, none or an option --options lists (below): an option name that isn't one is refused.
check_that 'a profile naming a listed option is accepted' probe_accepted 'int x' TEST_HOOKS
# Category - must not become an escape from a promised syscall set.
probe_category() {
    cp include/rorthox/syscalls.tbl "$OUT/table.tbl"
    printf '%s  future_call  all  %s  -  int (void)\n    category probe\n' "$next_number" "$1" >> "$OUT/table.tbl"
}
category_refused() {
    local rc=0
    probe_category "$1"
    rm -rf "$OUT/headers"
    run_gen || rc=$?
    [ "$rc" -eq 1 ] && grep -q "category $1" "$OUT/gen.log" && [ ! -e "$OUT/headers" ]
}
check_that 'a new row cannot use the always-allowed category' category_refused -
# The table's own row 30 pledge has category -: check_categories below finds its slot 0.
check_that 'an unknown category is refused' category_refused unknown
check_that 'exit must remain always allowed' bash -c '
    sed "/^9 /s/ - / stdio /" include/rorthox/syscalls.tbl > "$1/table.tbl"
    ! python3 scripts/gen-syscalls.py --arch i686 --table "$1/table.tbl" --no-lock --out "$1/headers" --options "$OPTIONS" 2> "$1/category.log" &&
    grep -q "exit must use category -" "$1/category.log"' _ "$OUT"
cat > "$OUT/categories.c" <<'C'
#include <stddef.h>
#include <stdint.h>
#include "rorthox-syscalls.h"
struct user_ptr { uint32_t addr; };
#define SYSCALL_CATEGORIES_DEFINE
#include "rorthox-syscall-kernel.h"
int main(void)
{
    if (RORTHOX_PLEDGE_STDIO != 1u || RORTHOX_PLEDGE_RPATH != 2u ||
        RORTHOX_PLEDGE_WPATH != 4u || RORTHOX_PLEDGE_CPATH != 8u ||
        RORTHOX_PLEDGE_PROC != 16u || RORTHOX_PLEDGE_TTY != 32u ||
        RORTHOX_PLEDGE_KLOG != 64u || RORTHOX_PLEDGE_DEBUG != 128u || RORTHOX_PLEDGE_ALL != 255u ||
        syscall_categories[SYSCALL_EXIT] != 0 || syscall_categories[SYSCALL_PLEDGE] != 0 ||
        syscall_categories[SYSCALL_SUM] != RORTHOX_PLEDGE_STDIO ||
        syscall_categories[SYSCALL_FILE_OPEN] != RORTHOX_PLEDGE_RPATH ||
        syscall_categories[SYSCALL_PROCESS_LOAD_START] != RORTHOX_PLEDGE_PROC ||
        syscall_categories[SYSCALL_UNLINK] != RORTHOX_PLEDGE_CPATH ||
        syscall_categories[SYSCALL_TERMINAL_MOVE_CURSOR] != RORTHOX_PLEDGE_TTY ||
        syscall_categories[SYSCALL_KLOG_READ] != RORTHOX_PLEDGE_KLOG)
        return 1;
#ifdef HOOK_ON
    return syscall_categories[SYSCALL_TRACE] != RORTHOX_PLEDGE_DEBUG;
#else
    return syscall_categories[SYSCALL_TRACE] != 0;
#endif
}
C
check_categories() { # <hook on|off>
    local enabled=() define=()
    if [ "$1" = on ]; then enabled=(--enabled "$OPTIONS"); define=(-DHOOK_ON); fi
    python3 scripts/gen-syscalls.py --arch i686 --table include/rorthox/syscalls.tbl --no-lock \
        --out "$OUT/categories" --options "$OPTIONS" "${enabled[@]}" > "$OUT/categories.log" 2>&1 &&
        "$HOST_CC" -std=gnu99 -Wall -Werror "${define[@]}" -I "$OUT/categories" "$OUT/categories.c" \
            -o "$OUT/categories-test" >> "$OUT/categories.log" 2>&1 &&
        "$OUT/categories-test" >> "$OUT/categories.log" 2>&1
}
check_that 'category bits and enabled syscall slots agree with the table' check_categories on
check_that 'an omitted profile has no category slot' check_categories off

check_that 'a profile naming an option that --options lacks is refused' probe_refused 'int x' NO_SUCH_OPTION

# --options lists the options a profile may name, --enabled the ones this build has on.
options_refused() {
    rm -rf "$OUT/headers"
    ! python3 scripts/gen-syscalls.py --arch i686 --table include/rorthox/syscalls.tbl --no-lock --out "$OUT/headers" \
        --options "$OPTIONS" --enabled "$1" > "$OUT/gen.log" 2>&1 && [ ! -e "$OUT/headers" ]
}
check_that 'an enabled option that is not in --options is refused' options_refused OTHER_OPTION

# The facts the generator writes, read back from the headers it makes: the string limits for the kernel
# and rorthox-syscall-types.h. A row with the profile TEST_HOOKS has a slot only when that option is on.
cp include/rorthox/syscalls.tbl "$OUT/table.tbl"
printf '%s  probe_str  all stdio - int (_In_z_(24) const char __user *s, _In_reads_or_z_(9) const char __user *t)\n    test row\n' \
    "$next_number" >> "$OUT/table.tbl"
printf '%s  probe_buf  all stdio - int (_In_reads_bytes_(n) const void __user *a, _Out_writes_z_(n) char __user *b, unsigned int n)\n    test row\n' \
    "$((next_number + 1))" >> "$OUT/table.tbl"
printf '%s  probe_obj  all stdio - int (_In_ struct x __user *a, _Out_ struct y __user *b, _Inout_ struct z __user *c, _Addr_ void __user *d)\n    test row\n' \
    "$((next_number + 2))" >> "$OUT/table.tbl"
printf '%s  probe_rng  all stdio - int (_In_range_(-5, 7) int v, _In_range_(0x10, UINT32_MAX) unsigned int w, _In_range_(-9223372036854775808, 0) int64_t o)\n    test row\n' \
    "$((next_number + 3))" >> "$OUT/table.tbl"
printf '%s  probe_hook  TEST_HOOKS stdio - int (int x)\n    test row\n' "$((next_number + 4))" >> "$OUT/table.tbl"
cat > "$OUT/facts.c" <<'C'
#define SYSCALL_TYPES_TABLE
#include <stdio.h>
#include "rorthox-syscall-types.h"
static int bad;
#define EXPECT(c) do { if (!(c)) { printf("not true: %s\n", #c); bad = 1; } } while (0)
int main(void)
{
    const struct syscall_type *s = &syscall_types[SYSCALL_PROBE_STR];
    EXPECT(s->result == SYSCALL_KIND_INT && s->nargs == 2);
    EXPECT(s->arg[0].kind == SYSCALL_KIND_STRING && s->arg[0].max == 24 && !(s->arg[0].flags & SYSCALL_ARG_CUT));
    EXPECT(s->arg[1].kind == SYSCALL_KIND_STRING && s->arg[1].max == 10 && (s->arg[1].flags & SYSCALL_ARG_CUT));
    s = &syscall_types[SYSCALL_PROBE_BUF];
    EXPECT(s->nargs == 3 && s->arg[0].kind == SYSCALL_KIND_BUF_IN && s->arg[0].length == 2);
    EXPECT(s->arg[1].kind == SYSCALL_KIND_BUF_OUT && s->arg[1].length == 2 && (s->arg[1].flags & SYSCALL_ARG_NUL));
    EXPECT(s->arg[2].kind == SYSCALL_KIND_UINT && s->arg[2].length == -1);
    s = &syscall_types[SYSCALL_PROBE_OBJ];
    EXPECT(s->nargs == 4 && s->arg[0].kind == SYSCALL_KIND_OBJ_IN && s->arg[1].kind == SYSCALL_KIND_OBJ_OUT);
    EXPECT(s->arg[2].kind == SYSCALL_KIND_OBJ_INOUT && s->arg[3].kind == SYSCALL_KIND_ADDR);
    s = &syscall_types[SYSCALL_PROBE_RNG];
    EXPECT(s->arg[0].kind == SYSCALL_KIND_INT && (s->arg[0].flags & SYSCALL_ARG_RANGE) && s->arg[0].lo == -5 && s->arg[0].hi == 7);
    EXPECT(s->arg[1].kind == SYSCALL_KIND_UINT && (s->arg[1].flags & SYSCALL_ARG_RANGE) && s->arg[1].lo == 16 && s->arg[1].hi == 4294967295LL);
    EXPECT(s->arg[2].kind == SYSCALL_KIND_INT64 && (s->arg[2].flags & SYSCALL_ARG_RANGE) && s->arg[2].lo == INT64_MIN && s->arg[2].hi == 0);
#ifdef HOOK_ON
    EXPECT(syscall_types[SYSCALL_PROBE_HOOK].result == SYSCALL_KIND_INT && syscall_types[SYSCALL_PROBE_HOOK].nargs == 1);
#else
    EXPECT(syscall_types[SYSCALL_PROBE_HOOK].result == SYSCALL_KIND_NONE);
#endif
    return bad;
}
C
type_facts() {   # <hook on|off>
    local enabled=() define=()
    if [ "$1" = on ]; then enabled=(--enabled TEST_HOOKS); define=(-DHOOK_ON); fi
    python3 scripts/gen-syscalls.py --arch i686 --table "$OUT/table.tbl" --no-lock --out "$OUT/types" --options "$OPTIONS" \
        ${enabled[@]+"${enabled[@]}"} > "$OUT/types.log" 2>&1 &&
        "$HOST_CC" -std=gnu99 -Wall -Werror ${define[@]+"${define[@]}"} -I "$OUT/types" "$OUT/facts.c" -o "$OUT/facts" >> "$OUT/types.log" 2>&1 &&
        "$OUT/facts" >> "$OUT/types.log" 2>&1
}
check_that 'the types header has the facts of every annotation (hook row on)' type_facts on
check_that 'the types header has no handler for a profile option that is off' type_facts off
# The string limits in the kernel header: a cut string needs room for its NUL.
string_limits() {
    printf '#include "isr80h/syscall.h"\n_Static_assert(SYSCALL_STRMAX_probe_str_s == 24 && SYSCALL_STRMAX_probe_str_t == 10, "limits");\n' > "$OUT/limits.c"
    i686-elf-gcc -std=gnu99 -ffreestanding -Wall -Werror -fsyntax-only -I "$OUT/types" -I build/config -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include \
        "$OUT/limits.c" > "$OUT/limits.log" 2>&1
}
check_that 'the kernel header has the string limits (a cut string one more, for its NUL)' string_limits

# Every handler that reads a string keeps its buffer as big as its row says (_Static_assert against
# SYSCALL_STRMAX_<call>_<param>): with the real table all handler files compile, and with any one
# string limit one smaller at least one of them doesn't.
python3 scripts/gen-syscalls.py --arch i686 --table include/rorthox/syscalls.tbl --no-lock --out "$OUT/limits-real" \
    --options "$OPTIONS" --enabled "$OPTIONS" > "$OUT/limits.log" 2>&1
handlers_compile() {   # <headers>: every kernel/isr80h/*.c compiles against the headers in that directory
    local file
    for file in kernel/isr80h/*.c; do
        i686-elf-gcc -std=gnu99 -ffreestanding -fno-builtin -mgeneral-regs-only -Wall -Werror -fsyntax-only \
            -I "$1" -I build/config -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I include "$file" >> "$OUT/handlers.log" 2>&1 || return 1
    done
}
mapfile -t string_limits < <(grep '^#define SYSCALL_STRMAX_' "$OUT/limits-real/rorthox-syscall-kernel.h")
check_that 'the real table has string limits' test "${#string_limits[@]}" -gt 0
check_that 'every handler file compiles with the string limits of the table' handlers_compile "$OUT/limits-real"
lowered_limit_refused() {   # <call>_<param> <limit>: only that limit one smaller, and a handler file fails
    rm -rf "$OUT/limits-smaller"
    python3 - "$1" "$OUT/smaller.tbl" <<'PY' &&
import pathlib, re, sys
key, out = sys.argv[1:]
rows = pathlib.Path('include/rorthox/syscalls.tbl').read_text().splitlines(keepends=True)
found = 0
for i, row in enumerate(rows):
    head = re.match(r'[0-9]+\s+(\S+)\s', row)
    for m in re.finditer(r'(?:_In_z_|_In_reads_or_z_)\(([0-9]+)\)\s+const char __user \*(\w+)', row if head else ''):
        if '%s_%s' % (head.group(1), m.group(2)) == key:
            found += 1
            rows[i] = row[:m.start(1)] + str(int(m.group(1)) - 1) + row[m.end(1):]
if found != 1:
    sys.exit('no single string %s in the table' % key)
pathlib.Path(out).write_text(''.join(rows))
PY
        python3 scripts/gen-syscalls.py --arch i686 --table "$OUT/smaller.tbl" --no-lock --out "$OUT/limits-smaller" \
            --options "$OPTIONS" --enabled "$OPTIONS" >> "$OUT/limits.log" 2>&1 &&
        grep -qx "#define SYSCALL_STRMAX_$1 $(($2 - 1))" "$OUT/limits-smaller/rorthox-syscall-kernel.h" &&
        ! handlers_compile "$OUT/limits-smaller"
}
for limit in "${string_limits[@]}"; do
    set -- $limit
    check_that "a smaller ${2#SYSCALL_STRMAX_} limit in the table stops a handler file compiling" \
        lowered_limit_refused "${2#SYSCALL_STRMAX_}" "$3"
done

# 64-bit arguments (int64_t, uint64_t) take two words on i686, low then high, and a call has at most
# six words. The fixture rows seek64 and span64 belong to this test.
cp include/rorthox/syscalls.tbl "$OUT/wide.tbl"
printf '%s  seek64  all stdio rorthox_seek64 int (int64_t off, int fd)\n    test row\n' "$next_number" >> "$OUT/wide.tbl"
printf '%s  span64  all stdio rorthox_span64 int (int fd, uint64_t from, uint64_t to)\n    test row\n' \
    "$((next_number + 1))" >> "$OUT/wide.tbl"
rm -rf "$OUT/wide"
python3 scripts/gen-syscalls.py --arch i686 --table "$OUT/wide.tbl" --no-lock --out "$OUT/wide" --options "$OPTIONS" \
    --enabled "$OPTIONS" > "$OUT/wide.log" 2>&1 || true
# The registers a user stub loads and the stack words it loads them from, read from the assembled stub.
stub_loads() {   # <function> <expected "reg offset" pairs>
    nasm -f elf32 -I "$OUT/wide/" -I build/config/ "$OUT/wide/rorthox-syscalls.asm" -o "$OUT/wide/stubs.o" \
        >> "$OUT/wide.log" 2>&1 &&
        i686-elf-objdump -D -M intel --disassemble="$1" "$OUT/wide/stubs.o" > "$OUT/wide/$1.dis" &&
        [ "$(sed -n 's/.*mov \{1,\}\(e[a-z][a-z]\),DWORD PTR \[ebp+0x\([0-9a-f]*\)\].*/\1 \2/p' "$OUT/wide/$1.dis" | paste -sd' ' -)" = "$2" ]
}
check_that 'a stub loads a 64-bit argument from two stack words into two registers' \
    stub_loads rorthox_seek64 'ebx 8 ecx c edx 10'
check_that 'a stub loads the words after a 64-bit argument into the next registers' \
    stub_loads rorthox_span64 'ebx 8 ecx c edx 10 esi 14 edi 18'
check_that 'three 64-bit arguments (six words) are accepted' probe_accepted 'int64_t a, uint64_t b, int64_t c'
check_that 'three 64-bit arguments and an int (seven words) are refused' probe_refused \
    'int64_t a, int64_t b, int64_t c, int d'
check_that 'a 64-bit argument in the sixth word only is refused' probe_refused \
    'int a, int b, int c, int d, int e, int64_t f'
arch_refused() {
    rm -rf "$OUT/headers"
    ! python3 scripts/gen-syscalls.py --table include/rorthox/syscalls.tbl --no-lock --out "$OUT/headers" \
        --options "$OPTIONS" "$@" > "$OUT/gen.log" 2>&1 && [ ! -e "$OUT/headers" ]
}
check_that 'an unknown architecture is refused' arch_refused --arch pdp11
check_that 'a run without an architecture is refused' arch_refused
wide_handler() {
    printf '#include "isr80h/syscall.h"\n%s\n' "$1" > "$OUT/wide/handler.c"
    i686-elf-gcc -std=gnu99 -ffreestanding -Wall -Werror -I "$OUT/wide" -I build/config -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include \
        -c "$OUT/wide/handler.c" -o "$OUT/wide/handler.o" > "$OUT/wide/handler.log" 2>&1
}
wide_handler_refused() { ! wide_handler "$1"; }
# The sys_seek64 prototype in the kernel header refuses it (conflicting types) before SYSCALL_ARG_FITS.
check_that 'a handler that takes a 64-bit argument as int is refused' wide_handler_refused \
    'SYSCALL_DEFINE2(seek64, int, off, int, fd) { return 0; }'
host_check syscall-wide $HOST_UBSAN -I "$OUT/wide" -- scripts/tests/host/syscall-wide.c --
host_cross_compiles() {
    i686-elf-gcc -std=gnu99 -ffreestanding -fno-builtin -Wall -Werror -I "$OUT/wide" -I build/config -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include \
        -I include -I scripts/tests/host -c scripts/tests/host/syscall-wide.c -o "$OUT/wide/syscall-wide.o" \
        > "$OUT/wide/cross.log" 2>&1
}
check_that 'the 64-bit argument host check compiles with i686-elf-gcc' host_cross_compiles
# The tracer reads argument i from word i: it must not build until it knows word offsets. It
# compiles against build/config with the wide table's headers over it, so the headers agree.
tracer_refused() {
    rm -rf "$OUT/wide-config" && cp -r build/config "$OUT/wide-config" && cp "$OUT"/wide/*.h "$OUT/wide-config/" &&
        ! i686-elf-gcc -std=gnu99 -ffreestanding -fno-builtin -mgeneral-regs-only -Wall -Werror -fsyntax-only \
            -I "$OUT/wide-config" -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I include kernel/isr80h/trace.c > "$OUT/wide/trace.log" 2>&1
}
check_that 'the tracer does not build while a row has a 64-bit argument' tracer_refused
tap_end syscall-table
