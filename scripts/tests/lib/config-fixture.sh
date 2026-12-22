# Fixtures for the tests of config.mk values (config-values, interrupt-count, program-lookup-config).
# Source after qemu-lib.sh, with OUT (the test's output directory) set.
#   config_set <NAME=value>...      CFG = a copy of Makefile and config.mk with those lines replaced
#   config_accept <header line> <NAME=value>...
#                                   make parses them with /bin/sh and with /bin/bash (SHELL=...), and the
#                                   rorthox-config.h it writes has that whole line (trailing blanks aside)
#   config_reject <needle> <NAME=value>...
#                                   make stops with both shells, at a $(error) of the Makefile ("<file>:<n>: ***")
#                                   that names <needle> (any case): the key, or one word of its check. The wording around it
#                                   is free; a later build error or another check's error doesn't count
#   config_refuse_override <KEY> <value>
#                                   KEY=value on the make command line stops make at an error that names KEY
#   accept / reject <tag> ...       the same as one check each (reject <tag> <needle> <NAME=value>...)
# Reproduce the tracked build graph in isolated Makefile fixtures.
build_tree_copy() {
    local dest="$1" source
    mkdir -p "$dest/scripts" "$dest/include/rorthox" "$dest/configs"
    cp -p Makefile config.mk Kconfig "$dest/"
    cp -p configs/*_defconfig "$dest/configs/"
    cp -p scripts/Kbuild.include scripts/Makefile.prog scripts/gen-syscalls.py scripts/syscall_table.py scripts/gen-compile-commands.py \
        scripts/check-kernel-fpu.py scripts/check-kernel-sections.py scripts/kconfig.py scripts/abi_lock.py scripts/gen-errors.py "$dest/scripts/"
    cp -p include/rorthox/syscalls.tbl include/rorthox/errors.tbl include/rorthox/abi.lock include/rorthox/time.h "$dest/include/rorthox/"
    while IFS= read -r source; do
        mkdir -p "$dest/$(dirname "$source")"
        cp -p "$source" "$dest/$source"
    done < <(find kernel programs \( -name Kbuild -o -name Kconfig -o -name Kconfig.debug -o -name linker.ld -o -path 'kernel/arch/*/Makefile' -o -path 'kernel/arch/*/config.mk' \))
}

CFG="$OUT/config"

config_set() {
    local pair name
    rm -rf "$CFG"
    build_tree_copy "$CFG"
    for pair in "$@"; do
        name="${pair%%=*}"
        NAME="$name" VALUE="${pair#*=}" awk \
            '$0 ~ "^" ENVIRON["NAME"] " = " { print ENVIRON["NAME"] " = " ENVIRON["VALUE"]; next } { print }' \
            "$CFG/config.mk" > "$CFG/config.tmp"
        mv "$CFG/config.tmp" "$CFG/config.mk"
        grep -qxF "$name = ${pair#*=}" "$CFG/config.mk" || return 1
    done
}

# config_make <shell> [make argument...]: make -n of the header it writes, the log in $CFG/make.log
config_make() {
    local sh="$1"
    shift
    make -s -C "$CFG" -n SHELL="$sh" "$@" build/config/rorthox-config.h > "$CFG/make.log" 2>&1
}

config_accept() {
    local line="$1" sh
    shift
    config_set "$@" || return 1
    for sh in /bin/sh /bin/bash; do config_make "$sh" || return 1; done
    make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/emit.log" 2>&1 &&
        sed 's/[[:space:]]*$//' "$CFG/build/config/rorthox-config.h" | grep -qxF -- "$line"
}

config_error() {   # <needle>: the last config_make failed at a Makefile error that names it
    grep -qiE "^[^:]+:[0-9]+: \*\*\* .*($1)" "$CFG/make.log"
}

config_reject() {
    local needle="$1" sh
    shift
    config_set "$@" || return 1
    for sh in /bin/sh /bin/bash; do
        if config_make "$sh"; then return 1; fi
        config_error "$needle" || return 1
    done
}

config_refuse_override() {
    local sh
    config_set || return 1
    for sh in /bin/sh /bin/bash; do
        if config_make "$sh" "$1=$2"; then return 1; fi
        config_error "$1" || return 1
    done
}

accept() {
    local tag="$1"
    shift
    check_that "accepted: $tag" config_accept "$@"
}

reject() {
    local tag="$1"
    shift
    check_that "rejected: $tag" config_reject "$@"
}
