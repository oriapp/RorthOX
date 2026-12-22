#!/usr/bin/env bash
# Static analysis over the build's own compile commands (build/compile_commands.json, written by
# make all): cppcheck on the kernel and on every program, clang-tidy (checks in .clang-tidy) on the
# kernel and on the stdlib and programs of the user image. Findings are printed and fail the test.
# Accepted ones are suppressed next to the line with the reason, or for test programs in
# scripts/analysis-suppressions.txt. No QEMU; writes only under build/tests/static-analysis.
# Skipped (77) without cppcheck or clang-tidy, unless RORTHOX_REQUIRE_ANALYSIS=1 (CI).
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1
OUT=${RORTHOX_TEST_ROOT:-build/tests}/static-analysis

tidy=$(command -v clang-tidy-18 || command -v clang-tidy)
if ! command -v cppcheck > /dev/null 2>&1 || [ -z "$tidy" ]; then
    if [ "${RORTHOX_REQUIRE_ANALYSIS:-0}" = 1 ]; then
        echo 'not ok 1 cppcheck and clang-tidy are installed'
        echo '1..1'
        exit 1
    fi
    echo 'static-analysis: cppcheck or clang-tidy missing, skipped' >&2
    exit 77
fi
if [ ! -f build/compile_commands.json ] || [ ! -f build/config/rorthox-config.env ]; then
    echo 'static-analysis: build/compile_commands.json or build/config/rorthox-config.env is missing (make all writes them)' >&2
    exit 1
fi
# cppcheck takes the type sizes from its platform, so it reads the build's own: on x86-64 a pointer,
# long and uintptr_t are 64 bits, and a shift of 39 in a page-table index is fine there.
. build/config/rorthox-config.env
case ${RORTHOX_ARCH:-} in
    i686) platform=unix32 ;;
    x86_64) platform=unix64 ;;
    *)
        echo "static-analysis: unknown architecture '${RORTHOX_ARCH:-}' in build/config/rorthox-config.env" >&2
        exit 1
        ;;
esac
rm -rf "$OUT"
mkdir -p "$OUT"

# One compile database per tree: kernel, programs (all of them) and user (the stdlib and the
# programs with `image := main`).
if ! python3 - "$OUT" << 'PY'; then
import json, os, pathlib, re, sys
out = pathlib.Path(sys.argv[1])
main = {p.parent.name for p in pathlib.Path('programs').glob('*/Kbuild')
        if re.search(r'^image\s*:=\s*main\s*$', p.read_text(), re.M)}
trees = {'kernel': [], 'programs': [], 'user': []}
for entry in json.load(open('build/compile_commands.json')):
    entry['directory'] = os.getcwd()
    parts = pathlib.PurePosixPath(entry['file']).parts
    tree = 'kernel' if parts[0] == 'kernel' else 'programs'
    trees[tree].append(entry)
    if tree == 'programs' and (parts[1] == 'stdlib' or parts[1] in main):
        trees['user'].append(entry)
for name, entries in trees.items():
    if not entries:
        sys.exit(f'no {name} sources in build/compile_commands.json')
    (out / name).mkdir()
    (out / name / 'compile_commands.json').write_text(json.dumps(entries, indent=2) + '\n')
    (out / f'{name}.files').write_text(''.join(e['file'] + '\n' for e in entries))
PY
    exit 1
fi

jobs=$(nproc 2> /dev/null || echo 1)
checks=0
failed=0
# check <name> <log> <command...>: one TAP line; the log is printed when the command fails.
check() {
    local name=$1 log=$2
    shift 2
    checks=$((checks + 1))
    if "$@" > "$log" 2>&1; then
        echo "ok $checks $name"
    else
        echo "not ok $checks $name"
        sed 's/^/# /' "$log"
        failed=1
    fi
}

# cppcheck can't expand kconfig.h's IS_ENABLED placeholder trick and would skip every file that
# uses it, so it reads an equivalent instead: kconfig.h is left out, the config header comes
# first and IS_ENABLED(CONFIG_X) is CONFIG_X (1 when enabled, an unknown name otherwise).
run_cppcheck() {
    cppcheck --project="$OUT/$1/compile_commands.json" --platform="$platform" \
        --enable=warning,portability,performance --inline-suppr --error-exitcode=1 --quiet -j "$jobs" \
        --suppressions-list=scripts/analysis-suppressions.txt \
        -USEEK_SET -USEEK_CUR -USEEK_END -DRORTHOX_KCONFIG_H '-DIS_ENABLED(option)=option' \
        --include="$PWD/build/config/rorthox-config.h" \
        --template='{file}:{line}: {severity} {id}: {message}'
}
# The extra arguments silence clang's notes about gcc-only flags in the build's commands. One file
# per clang-tidy run: several files in one run share analyzer state and give false findings.
run_tidy() {
    xargs -a "$OUT/$1.files" -P "$jobs" -n 1 "$tidy" -p "$OUT/$1" --quiet \
        --extra-arg=-Wno-unknown-warning-option --extra-arg=-Wno-ignored-optimization-argument \
        --extra-arg=-Wno-unused-command-line-argument
}

check 'cppcheck: kernel' "$OUT/cppcheck-kernel.log" run_cppcheck kernel
check 'cppcheck: programs' "$OUT/cppcheck-programs.log" run_cppcheck programs
check 'clang-tidy: kernel' "$OUT/clang-tidy-kernel.log" run_tidy kernel
check 'clang-tidy: stdlib and user-image programs' "$OUT/clang-tidy-user.log" run_tidy user
echo "1..$checks"
exit "$failed"
