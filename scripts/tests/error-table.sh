#!/usr/bin/env bash
# The error table (include/rorthox/errors.tbl): scripts/gen-errors.py refuses a table that has a gap, a
# duplicate number or name, a bad name or a long or unprintable message; a locked error can't change its
# name, be removed or be renumbered, and a new one needs `make abi-lock`; the committed status.h and
# docs/errors.md are what the generator writes; errname() and errmsg() answer for every row and for
# numbers outside the table. Each case edits a copy of the table; a refusal exits 1, names the row's
# line and writes nothing.
#
# Env: HOST_CC=cc
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
OUT=${RORTHOX_TEST_ROOT:-build/tests}/error-table
. ./scripts/tests/lib/config-fixture.sh
rm -rf "$OUT"
mkdir -p "$OUT"
TABLE=include/rorthox/errors.tbl
LOCK=include/rorthox/abi.lock
STATUS=include/rorthox/status.h
DOCS=docs/errors.md

# edit.py <op> <name> [<value>]: change the row of error <name> in a copy of the table, by its fields.
#   nr <name> <nr>       new number      name <name> <new>   new name      msg <name> <text>   new message
#   del <name>           drop the row    add - <row>         append a row
cat > "$OUT/edit.py" <<'PY'
import sys
op, name, *rest = sys.argv[1:]
rows = open(sys.argv[0].replace('edit.py', 'in.tbl')).read().splitlines(keepends=True)
if op == 'add':
    rows.append(rest[0] + '\n')
else:
    i = next(i for i, row in enumerate(rows) if row[:1].isdigit() and row.split()[1] == name)
    if op == 'del':
        del rows[i]
    else:
        fields = rows[i].rstrip('\r\n').split(None, 2)
        fields[{'nr': 0, 'name': 1, 'msg': 2}[op]] = rest[0]
        rows[i] = ' '.join(fields) + '\n'
open(sys.argv[0].replace('edit.py', 'table.tbl'), 'w').write(''.join(rows))
PY
edit() { cp "$TABLE" "$OUT/in.tbl" && python3 "$OUT/edit.py" "$@"; }
edit_more() { cp "$OUT/table.tbl" "$OUT/in.tbl" && python3 "$OUT/edit.py" "$@"; }   # a second edit on top of the first
line_of() { awk -v n="$1" '$2 == n { print NR }' "$TABLE"; }   # the line of error <name> in the committed table
# The last row of the committed table and the number a new error gets.
LAST_NR=$(awk '/^[0-9]/ { n = $1 } END { print n }' "$TABLE")
LAST_NAME=$(awk '/^[0-9]/ { n = $2 } END { print n }' "$TABLE")
NEXT=$((LAST_NR + 1))

gen() {   # <table> [<lock>|--no-lock]: the generator, writing everything it can into a fresh $OUT/gen
    local options=()
    if [ "${2:-}" = --no-lock ]; then options=(--no-lock)
    elif [ -n "${2:-}" ]; then options=(--lock "$2")
    fi
    rm -rf "$OUT/gen"
    python3 scripts/gen-errors.py --table "$1" "${options[@]}" --out "$OUT/gen/config" \
        --status "$OUT/gen/status.h" --docs "$OUT/gen/errors.md" > "$OUT/gen.log" 2>&1
}
accepted() { gen "$@" && [ -s "$OUT/gen/status.h" ] && [ -s "$OUT/gen/errors.md" ] && [ -s "$OUT/gen/config/rorthox-errors.h" ]; }
refused() {   # <table> <lock|--no-lock> <word> [<line>]: exit 1, the message names <word> (and errors.tbl:<line>:), nothing written
    local rc=0
    gen "$1" "$2" || rc=$?
    [ "$rc" -eq 1 ] && grep -qw -- "$3" "$OUT/gen.log" && [ ! -e "$OUT/gen" ] &&
        { [ -z "${4:-}" ] || grep -q "errors.tbl:$4:" "$OUT/gen.log"; }
}
table_refused() { local word="$1"; shift; edit "$@" && refused "$OUT/table.tbl" --no-lock "$word"; }
row_refused() {   # the same, and the message names the line of the edited row (<name> is the row's name in the committed table)
    local word="$1"; shift
    edit "$@" && refused "$OUT/table.tbl" --no-lock "$word" "$(line_of "$2")"
}
valid_edit() { edit "$@" && accepted "$OUT/table.tbl" --no-lock; }
locked_edit() { edit "$@" && accepted "$OUT/table.tbl" "$LOCK"; }
# A table that is valid on its own and refused only by the lock.
lock_refused() { local word="$1"; shift; edit "$@" && accepted "$OUT/table.tbl" --no-lock && refused "$OUT/table.tbl" "$LOCK" "$word"; }

check_that 'the committed table and lock are accepted' accepted "$TABLE" "$LOCK"
LONG48=$(printf 'm%.0s' $(seq 48))
check_that 'a 48 character message is accepted' valid_edit msg ENOSPC "$LONG48"
check_that 'a new row after the last is accepted without the lock' valid_edit add - "$NEXT ENEWONE a new error"
check_that 'a duplicate number is refused at its row' row_refused 11 nr ENOSPC 11
check_that 'a duplicate name is refused at its row' row_refused EBADF name ENOSPC EBADF
check_that 'a number that skips one is refused at the row after the gap' row_refused "$LAST_NR" nr "$LAST_NAME" "$((LAST_NR + 2))"
check_that 'a row removed from the middle leaves a gap and is refused' table_refused 12 del ENOSPC
check_that 'a lowercase name is refused at its row' row_refused enospc name ENOSPC enospc
check_that 'a name without the E prefix is refused at its row' row_refused NOSPC name ENOSPC NOSPC
check_that 'a name with a hyphen is refused at its row' row_refused E-NOSPC name ENOSPC E-NOSPC
check_that 'a 49 character message is refused at its row' row_refused ENOSPC msg ENOSPC "${LONG48}m"
check_that 'an unprintable message is refused at its row' row_refused ENOSPC msg ENOSPC $'no\001space'
check_that 'a backslash in a message is refused at its row' row_refused ENOSPC msg ENOSPC 'no\space'
check_that 'a trigraph in a message is refused at its row' row_refused ENOSPC msg ENOSPC 'what??/'
check_that 'number 0 is refused at its row' row_refused 0 nr EIO 0

# The lock: the numbers are taken for good.
swapped_numbers() { edit nr ENOENT 11 && edit_more nr EBADF 10 && accepted "$OUT/table.tbl" --no-lock && refused "$OUT/table.tbl" "$LOCK" ENOENT; }
check_that 'swapping the numbers of two errors is refused, naming one' swapped_numbers
check_that 'renaming a locked error is refused' lock_refused EIO name EIO EIOERR
check_that 'dropping the last locked error is refused' lock_refused "$LAST_NAME" del "$LAST_NAME"
check_that 'a new message for a locked error passes' locked_edit msg EIO 'the disk failed'
check_that 'a new error without a lock row is refused, naming it' lock_refused ENEWONE add - "$NEXT ENEWONE a new error"
bad_lock() {
    sed 's/^error 10 ENOENT$/error 10 ENOFILE/' "$LOCK" > "$OUT/abi.lock"
    ! cmp -s "$LOCK" "$OUT/abi.lock" && refused "$TABLE" "$OUT/abi.lock" ENOENT
}
check_that 'a hand-edited lock row is refused' bad_lock

# The real Makefile in a copy of the build tree: a bad table stops the build; a new error needs make abi-lock.
make_in_copy() { make -s -C "$OUT/copy" "$@" > "$OUT/make.log" 2>&1; }
fresh_copy() { rm -rf "$OUT/copy"; build_tree_copy "$OUT/copy"; }
bad_table_stops_build() {
    fresh_copy
    awk '$1 == 12 { $1 = 11 } { print }' "$TABLE" > "$OUT/copy/$TABLE"
    if make_in_copy build/config/rorthox-config.h; then return 1; fi
    grep -q 'errors.tbl:' "$OUT/make.log" && [ ! -e "$OUT/copy/build/config/rorthox-config.h" ]
}
check_that 'a bad table stops the build before any header is written' bad_table_stops_build
unlocked_error_stops_build() {
    fresh_copy
    printf '%s  ENEWONE     a new error\n' "$NEXT" >> "$OUT/copy/$TABLE"
    if make_in_copy build/config/rorthox-config.h; then return 1; fi
    grep -qw ENEWONE "$OUT/make.log" && [ ! -e "$OUT/copy/build/config/rorthox-config.h" ]
}
check_that 'an unlocked error stops the build' unlocked_error_stops_build
abi_lock_appends() {
    cp "$OUT/copy/$LOCK" "$OUT/lock.before"
    make_in_copy abi-lock || return 1
    cmp -s <(head -n "$(wc -l < "$OUT/lock.before")" "$OUT/copy/$LOCK") "$OUT/lock.before" &&
        [ "$(tail -n +"$(($(wc -l < "$OUT/lock.before") + 1))" "$OUT/copy/$LOCK")" = "error $NEXT ENEWONE" ]
}
check_that 'make abi-lock appends exactly that error and nothing before it changes' abi_lock_appends
build_passes_after_lock() {
    cp "$OUT/copy/$LOCK" "$OUT/lock.after"
    make_in_copy build/config/rorthox-config.h && [ -s "$OUT/copy/build/config/rorthox-errors.h" ] &&
        cmp -s "$OUT/lock.after" "$OUT/copy/$LOCK"
}
check_that 'the build with the locked error leaves the lock as it was' build_passes_after_lock

# The two committed files are what the generator writes (one freshness check for the generator).
committed_files_fresh() {
    accepted "$TABLE" "$LOCK" && cmp -s "$OUT/gen/status.h" "$STATUS" && cmp -s "$OUT/gen/errors.md" "$DOCS"
}
check_that 'the committed status.h and docs/errors.md are what the generator writes' committed_files_fresh

# errname() and errmsg(), on the host under ASan and UBSan, with the real errname.c and the generator's list.
HOST_LOG="$OUT/host-error-names.log"
gen "$TABLE" "$LOCK" || true   # accepted above; the list is what the host build reads
mkdir -p "$OUT/host"
cp -r "$OUT/gen/config/." "$OUT/host/"
host_build_ok() {
    "${HOST_CC:-cc}" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w -fsanitize=address,undefined \
        -fno-sanitize-recover=all -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I "$OUT/host" \
        scripts/tests/host/error-names.c kernel/klog/errname.c -o "$OUT/host/error-names" > "$OUT/host-build.log" 2>&1
}
host_run_ok() {
    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1 timeout 60 "$OUT/host/error-names" "$TABLE" > "$HOST_LOG" 2>&1
}
check_that 'errname.c builds against rorthox-errors.h and status.h' host_build_ok
check_that 'the host check of errname and errmsg exits with status 0' host_run_ok
host_cases "errname" checks names messages outside
# A status.h that differs from the table stops the kernel build (a static assert in errname.c).
stale_status_stops_build() {
    local cc=("${HOST_CC:-cc}" -std=gnu99 -fsyntax-only -w -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I "$OUT/host")
    mkdir -p "$OUT/stale"
    awk '$2 == "ENOENT" { sub(/ 10/, " 11") } { print }' "$STATUS" > "$OUT/stale/status.h"
    ! cmp -s "$STATUS" "$OUT/stale/status.h" &&
        "${cc[@]}" -include "$STATUS" kernel/klog/errname.c > "$OUT/same.log" 2>&1 &&
        ! "${cc[@]}" -include "$OUT/stale/status.h" kernel/klog/errname.c > "$OUT/stale.log" 2>&1 &&
        grep -qw ENOENT "$OUT/stale.log"
}
check_that 'a status.h with a changed number stops errname.c from compiling' stale_status_stops_build
tap_end error-table
