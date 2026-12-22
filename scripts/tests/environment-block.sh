#!/usr/bin/env bash
#
# The environment block (docs/processes.md "Environment"): the kernel's check and default block
# (kernel/task/environment.c) and the user library's own check, getenv, setenv and unsetenv
# (programs/stdlib/src/environment.c). Host and build checks only, no QEMU; environment.sh runs
# the real kernel.
#
# 1. scripts/tests/host/environment-block.c with the sanitizers: fixed blocks with their verdict on
#    both checks, the default block, random setenv and unsetenv calls against a model, and random
#    blocks on which both checks must agree (seed and count below).
# 2. config.mk (scripts/tests/lib/config-fixture.sh): a DEFAULT_PATH of two other directories is
#    written to rorthox-config.h, and environment_default built against that header gives
#    "PATH=" and it. make refuses (with an error that names the key) a DEFAULT_PATH with a space,
#    an entry without "<digit>:/", an empty entry or value, a quote, a '$', one that doesn't fit
#    ENVIRONMENT_SIZE, an ENVIRONMENT_SIZE over 4096, and either key on the command line.
#
# Env: ENVIRONMENT_SEED=1   ENVIRONMENT_CALLS=20000   HOST_CC=cc   OBJCOPY=objcopy

set -euo pipefail
cd "$(dirname "$0")/../.."
OBJCOPY="${OBJCOPY:-objcopy}"
. ./scripts/qemu-lib.sh

SEED="${ENVIRONMENT_SEED:-1}"
CALLS="${ENVIRONMENT_CALLS:-20000}"
host_begin environment-block kernel/task/environment.c programs/stdlib/src/environment.c

# user_lib <config dir>: the library's environment.c on its own, every symbol prefixed with "user_".
user_lib() {
    "$HOST_CC" -std=gnu99 -g -O0 -ffreestanding -fno-builtin -fno-stack-protector -w \
        -I programs/stdlib/src -I "$1" -c programs/stdlib/src/environment.c -o "$OUT/user-environment.o" &&
        "$OBJCOPY" --prefix-symbols=user_ "$OUT/user-environment.o" "$OUT/user-environment-prefixed.o"
}

default_path() {
    sed -n 's/^#define RORTHOX_DEFAULT_PATH "\(.*\)"$/\1/p' "$1/rorthox-config.h"
}

echo "environment-block: host check, seed $SEED, $CALLS random calls"
if user_lib build/config > "$OUT/user-build.log" 2>&1; then :; else head -n 10 "$OUT/user-build.log" | sed 's/^/  /'; fi
host_check environment-block $HOST_UBSAN -- scripts/tests/host/environment-block.c kernel/task/environment.c \
    "$OUT/user-environment-prefixed.o" -- "$(default_path build/config)" "$SEED" "$CALLS"
host_cases "host check" checks table default library random

echo "environment-block: config.mk"
. ./scripts/tests/lib/config-fixture.sh
two='0:/tools/;1:/x/y.z/'
accept "a DEFAULT_PATH of two directories" "#define RORTHOX_DEFAULT_PATH \"$two\"" "DEFAULT_PATH=$two"
# The default block of that build: the kernel's environment_default against the header just written.
fixture_default() {
    user_lib "$CFG/build/config" > "$OUT/fixture-build.log" 2>&1 &&
        "$HOST_CC" -std=gnu99 -g -O0 -fno-builtin -no-pie -fno-pie -w $HOST_UBSAN -I kernel -I kernel/arch/i686 -I kernel/arch/i686/task -I kernel/arch/x86 -I kernel/arch/i686/include -I include \
            -I "$CFG/build/config" -I scripts/tests/host scripts/tests/host/environment-block.c kernel/task/environment.c \
            "$OUT/user-environment-prefixed.o" -o "$OUT/host-fixture" >> "$OUT/fixture-build.log" 2>&1 &&
        ASAN_OPTIONS=detect_leaks=0 "$OUT/host-fixture" "$two" 1 200 > "$OUT/host-fixture.log" 2>&1 &&
        grep -qE '^  default: [1-9][0-9]* checks, 0 failed$' "$OUT/host-fixture.log"
}
check_that "the default block of that build is PATH=<those two>" fixture_default
accept "ENVIRONMENT_SIZE 4096" "#define RORTHOX_ENVIRONMENT_SIZE 4096" "ENVIRONMENT_SIZE=4096"

rejected() { reject "$1" DEFAULT_PATH "DEFAULT_PATH=$2"; }
rejected space         "0:/bin/; 0:/"
rejected space-inside  "0:/a b/"
rejected no-drive      "/bin/"
rejected no-root       "0:bin/"
rejected two-digits    "10:/"
rejected letter-drive  "a:/"
rejected empty         ""
rejected empty-entry   "0:/;;0:/bin/"
rejected trailing      "0:/;"
rejected quote         '0:/a"b/'
rejected apostrophe    "0:/it's/"
rejected backslash     '0:/a\b/'
rejected dollar        '0:/$$x/'
# "PATH=", 1018 characters and a NUL fill ENVIRONMENT_SIZE (1024) exactly; one character more is refused.
fit="0:/$(printf 'a%.0s' $(seq 1 1015))"
accept "a DEFAULT_PATH that fills ENVIRONMENT_SIZE" "#define RORTHOX_DEFAULT_PATH \"$fit\"" "DEFAULT_PATH=$fit" "ENVIRONMENT_SIZE=1024"
reject "a DEFAULT_PATH one character over ENVIRONMENT_SIZE" DEFAULT_PATH "DEFAULT_PATH=${fit}a" "ENVIRONMENT_SIZE=1024"
reject "ENVIRONMENT_SIZE too small for PATH=<DEFAULT_PATH>" DEFAULT_PATH "ENVIRONMENT_SIZE=16"
reject "ENVIRONMENT_SIZE over 4096" ENVIRONMENT_SIZE "ENVIRONMENT_SIZE=4097"
check_that "DEFAULT_PATH on the make command line is refused" config_refuse_override DEFAULT_PATH 0:/
check_that "ENVIRONMENT_SIZE on the make command line is refused" config_refuse_override ENVIRONMENT_SIZE 2048
host_end
