#!/usr/bin/env bash
# Changed C lines are checked; existing untouched style is not rewritten.
set -euo pipefail
cd "$(dirname "$0")/../.."

if ! command -v clang-format-18 >/dev/null 2>&1 ||
   ! git clang-format-18 -h >/dev/null 2>&1; then
    echo 'format-check requires clang-format-18 and git clang-format-18' >&2
    exit 77
fi
checker=$PWD/scripts/check-format.sh
style=$PWD/.clang-format
out=${RORTHOX_TEST_ROOT:-build/tests}/format-check
rm -rf "$out"
mkdir -p "$out/repo"
cd "$out/repo"
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
git init -q
git config user.name fixture
git config user.email fixture@example.invalid
cp "$style" .clang-format
printf 'int old( void ) {return 1;}\n' > fixture.c
printf 'int old_header( void );\n' > fixture.h
git add .clang-format fixture.c fixture.h
git commit -qm base
base=$(git rev-parse HEAD)

checks=0
check() {
    local name=$1 expected=$2 rc=0
    checks=$((checks + 1))
    if "$checker" "$base" > result.txt 2>&1; then rc=0; else rc=$?; fi
    if [ "$rc" -eq "$expected" ]; then
        echo "ok $checks $name"
    else
        echo "not ok $checks $name (exit $rc, expected $expected)"
        cat result.txt
        exit 1
    fi
}

# An untouched, deliberately old-style function must not be checked.
printf '\nint good(void){return 2;}\n' >> fixture.c
clang-format-18 -i --lines=3:3 fixture.c
git add fixture.c
git commit -qm 'add formatted function'
check 'untouched old style and formatted change' 0

# A newly changed line in the same file must be refused and show its diff.
git reset -q --hard "$base"
printf 'int old( void ) {return 3;}\n' > fixture.c
git add fixture.c
git commit -qm 'change unformatted function'
check 'unformatted changed line' 1
checks=$((checks + 1))
if grep -q '^diff --git ' result.txt; then
    echo "ok $checks format diff shown"
else
    echo "not ok $checks format diff shown"
    exit 1
fi
# Header edits obey the same changed-line rule.
git reset -q --hard "$base"
printf 'int changed_header( void );\n' > fixture.h
git add fixture.h
git commit -qm 'change unformatted header'
check 'unformatted changed header' 1
echo "1..$checks"
