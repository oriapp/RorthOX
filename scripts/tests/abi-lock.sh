#!/usr/bin/env bash
# The syscall ABI lock (include/rorthox/abi.lock): once a number is locked, its name, result type and
# argument types can't change, a retired number stays taken, and a new row needs `make abi-lock`.
# Each case edits a copy of the table or of the lock. The generator and the real Makefile (in a copy of
# the build tree) must refuse a bad edit, name the row, and write no header.
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
OUT=${RORTHOX_TEST_ROOT:-build/tests}/abi-lock
. ./scripts/tests/lib/config-fixture.sh
rm -rf "$OUT"
mkdir -p "$OUT"
TABLE=include/rorthox/syscalls.tbl
LOCK=include/rorthox/abi.lock
# The Kconfig options the table's rows name, all on as in the test build.
OPTIONS=$(awk '$1 ~ /^[0-9]+$/ && $3 != "all" && $3 != "none" { print $3 }' "$TABLE" | sort -u | paste -sd, -)

# edit.py <in> <out> {<nr> <old> <new>}...: in the first line of syscall <nr>'s row replace <old> by <new>
# (<new> "-" deletes the row and its description lines). Rows are found before any edit, so a swap works.
cat > "$OUT/edit.py" <<'PY'
import re, sys
src, dst, *edits = sys.argv[1:]
rows = open(src).read().splitlines(keepends=True)
find = lambda nr: next(i for i, row in enumerate(rows) if re.match(nr + r'\s', row))
todo = [(find(nr), old, new) for nr, old, new in zip(edits[0::3], edits[1::3], edits[2::3])]
gone = set()
for i, old, new in todo:
    if not old.startswith('@') and old not in rows[i]:
        sys.exit('no %r in %r' % (old, rows[i]))
    if new == '-':
        gone.add(i)
        while i + 1 < len(rows) and rows[i + 1].startswith(' '):
            i += 1
            gone.add(i)
    elif old.startswith('@type:') or old.startswith('@name:') or old == '@append':
        start = rows[i].index('(') + 1
        end = rows[i].rindex(')')
        params = re.split(r', (?![^()]*\))', rows[i][start:end])
        if old == '@append':
            params.append(new)
        else:
            op, position, kind = old.split(':')
            at = int(position) - 1
            if at >= len(params):
                sys.exit('missing argument %s in %r' % (position, rows[i]))
            match = re.fullmatch(r'((?:_[A-Za-z_]+_(?:\([^()]*\))? )*)(.+?)\s+([a-z][a-z0-9_]*)', params[at])
            if not match or match.group(2) != kind:
                sys.exit('no type %r at argument %s in %r' % (kind, position, rows[i]))
            params[at] = match.group(1) + (new if op == '@name' else new + ' ' + match.group(3))
        rows[i] = rows[i][:start] + ', '.join(params) + rows[i][end:]
    else:
        rows[i] = rows[i].replace(old, new, 1)
open(dst, 'w').write(''.join(rows[i] for i in range(len(rows)) if i not in gone))
PY
edit() { python3 "$OUT/edit.py" "$TABLE" "$OUT/table.tbl" "$@"; }

gen() {   # <table> [<lock>|--no-lock]: the generator as the Makefile runs it, into a fresh header directory
    local options=()
    if [ "${2:-}" = --no-lock ]; then options=(--no-lock)
    elif [ -n "${2:-}" ]; then options=(--lock "$2")
    fi
    rm -rf "$OUT/headers"
    python3 scripts/gen-syscalls.py --arch i686 --table "$1" "${options[@]}" --out "$OUT/headers" \
        --options "$OPTIONS" --enabled "$OPTIONS" > "$OUT/gen.log" 2>&1
}
accepted() { gen "$@" && [ -s "$OUT/headers/rorthox-syscalls.h" ]; }
refused() {   # <table> <lock> <word>: exit status 1, the message names <word>, no header is written
    local rc=0
    gen "$1" "$2" || rc=$?
    [ "$rc" -eq 1 ] && grep -qw -- "$3" "$OUT/gen.log" && [ ! -e "$OUT/headers" ]
}
# A refused edit is a valid table on its own: only the lock refuses it.
table_refused() { local name="$1"; shift; edit "$@" && accepted "$OUT/table.tbl" --no-lock && refused "$OUT/table.tbl" "$LOCK" "$name"; }
table_accepted() { edit "$@" && accepted "$OUT/table.tbl" "$LOCK"; }

check_that 'the committed lock matches the table' accepted "$TABLE" "$LOCK"
check_categories_locked() {
    sed 's/^category 3 cpath$/category 3 renamed/' "$LOCK" > "$OUT/abi.lock"
    ! cmp -s "$LOCK" "$OUT/abi.lock" && refused "$TABLE" "$OUT/abi.lock" category
}
check_that 'changing a locked category name is refused' check_categories_locked

check_that 'swapping two numbers is refused, naming a row' table_refused file_read 14 '14 ' '15 ' 15 '15 ' '14 '
check_that 'retyping an argument is refused' table_refused file_seek 16 '@type:2:int' 'unsigned int'
check_that 'changing a result type is refused' table_refused sleep 12 'int (' 'uint32_t ('
check_that 'renaming a syscall is refused' table_refused get_ticks 19 'get_ticks' 'get_ticks_renamed'
check_that 'dropping a const from an argument is refused' table_refused file_write 15 'const void __user' 'void __user'
check_that 'adding an argument is refused' table_refused sleep 12 '@append' 'int flags'
read -r last_locked last_name < <(awk '/^syscall [0-9]+ / { number=$2; name=$3 } END { print number, name }' "$LOCK")
next_number=$((last_locked + 1))
check_that 'removing a locked row is refused' table_refused "$last_name" "$last_locked" "$last_name" -
# A retired row (profile none) keeps its number, name and types.
check_that 'retiring a row passes' table_accepted 27 ' TEST_HOOKS ' ' none '
check_that 'reusing a retired number with a new name is refused' \
    table_refused debug_other 27 ' TEST_HOOKS ' ' none ' 27 debug_exit debug_other
check_that 'retyping a retired row is refused' \
    table_refused debug_exit 27 ' TEST_HOOKS ' ' none ' 27 '@type:1:int' 'uint32_t'
check_that 'renaming a parameter passes' table_accepted 18 '@name:1:int' 'int handle'
# The lock itself is checked too: a hand-edited row no longer matches the table.
lock_refused() {
    sed 's/^syscall 12 sleep int (int)$/syscall 12 sleep int (unsigned int)/' "$LOCK" > "$OUT/abi.lock"
    ! cmp -s "$LOCK" "$OUT/abi.lock" && refused "$TABLE" "$OUT/abi.lock" sleep
}
check_that 'a hand-edited lock row is refused' lock_refused

# An appended row, through the real Makefile in a copy of the build tree.
APPENDED="$next_number  future_call  all  stdio  rorthox_future_call  int (int x, _In_z_(16) const char __user *s)"
make_in_copy() { make -s -C "$OUT/copy" "$@" > "$OUT/make.log" 2>&1; }
fresh_copy() {
    rm -rf "$OUT/copy"
    build_tree_copy "$OUT/copy"
    printf '%s\n    appended by the abi-lock test\n' "$APPENDED" >> "$OUT/copy/$TABLE"
}
unlocked_row_stops_build() {
    fresh_copy
    if make_in_copy build/config/rorthox-config.h; then return 1; fi
    grep -qw future_call "$OUT/make.log" && [ ! -e "$OUT/copy/build/config/rorthox-config.h" ]
}
check_that 'an unlocked row stops the build before any header is written' unlocked_row_stops_build
abi_lock_appends() {
    cp "$OUT/copy/$LOCK" "$OUT/lock.before"
    make_in_copy abi-lock || return 1
    # exactly the new row is appended; the rows before it are untouched
    cmp -s <(head -n "$(wc -l < "$OUT/lock.before")" "$OUT/copy/$LOCK") "$OUT/lock.before" &&
        [ "$(tail -n +"$(($(wc -l < "$OUT/lock.before") + 1))" "$OUT/copy/$LOCK")" = \
          "syscall $next_number future_call int (int, const char __user *)" ]
}
check_that 'make abi-lock appends exactly that row' abi_lock_appends
build_keeps_lock() {
    cp "$OUT/copy/$LOCK" "$OUT/lock.after-abi-lock"
    make_in_copy build/config/rorthox-config.h &&
        [ -s "$OUT/copy/build/config/rorthox-syscalls.h" ] &&
        cmp -s "$OUT/lock.after-abi-lock" "$OUT/copy/$LOCK"
}
check_that 'the build then passes and leaves the lock as it was' build_keeps_lock
abi_lock_idempotent() {
    cp "$OUT/copy/$LOCK" "$OUT/lock.before"
    make_in_copy abi-lock && cmp -s "$OUT/lock.before" "$OUT/copy/$LOCK"
}
check_that 'make abi-lock again changes nothing' abi_lock_idempotent
# The lock records names and types, not annotations: a new limit on a locked row reaches the headers
# and leaves the lock bytes alone.
reannotated_row_keeps_lock() {
    sed '/ future_call /s/_In_z_(16)/_In_z_(40)/' "$OUT/copy/$TABLE" > "$OUT/table.new" &&
        ! cmp -s "$OUT/table.new" "$OUT/copy/$TABLE" &&
        cp "$OUT/table.new" "$OUT/copy/$TABLE" &&
        cp "$OUT/copy/$LOCK" "$OUT/lock.before" &&
        make_in_copy build/config/rorthox-config.h &&
        grep -qx '#define SYSCALL_STRMAX_future_call_s 40' "$OUT/copy/build/config/rorthox-syscall-kernel.h" &&
        cmp -s "$OUT/lock.before" "$OUT/copy/$LOCK"
}
check_that 'a new string limit on a locked row builds and leaves the lock as it was' reannotated_row_keeps_lock
retyped_row_keeps_lock() {
    fresh_copy
    python3 "$OUT/edit.py" "$OUT/copy/$TABLE" "$OUT/copy/$TABLE.new" 12 '@type:1:int' 'unsigned int' &&
        mv "$OUT/copy/$TABLE.new" "$OUT/copy/$TABLE" &&
        cp "$OUT/copy/$LOCK" "$OUT/lock.before"
    if make_in_copy abi-lock; then return 1; fi
    grep -qw sleep "$OUT/make.log" && cmp -s "$OUT/lock.before" "$OUT/copy/$LOCK"
}
check_that 'make abi-lock with a retyped row refuses and leaves the lock bytes' retyped_row_keeps_lock
missing_lock_stops_build() {
    fresh_copy
    rm "$OUT/copy/$LOCK"
    if make_in_copy build/config/rorthox-config.h; then return 1; fi
    [ ! -e "$OUT/copy/build/config/rorthox-config.h" ]
}
check_that 'a missing lock stops the build' missing_lock_stops_build
tap_end abi-lock
