#!/usr/bin/env bash
# Kconfig profiles and local configuration changes; no guest boot.
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
OUT=${RORTHOX_TEST_ROOT:-build/tests}/kconfig
rm -rf "$OUT"
mkdir -p "$OUT"
. ./scripts/tests/lib/config-fixture.sh

for profile in debug test release; do
    check_that "$profile defconfig is minimal" python3 scripts/kconfig.py check-defconfig "configs/${profile}_defconfig"
done

config_set
printf 'CONFIG_UNRECOGNIZED=y\n' >> "$CFG/configs/test_defconfig"
unknown_rejected() {
    if make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/unknown.log" 2>&1; then return 1; fi
    grep -q 'configs/test_defconfig:[0-9][0-9]*:.*UNRECOGNIZED' "$CFG/unknown.log"
}
check_that "an unknown defconfig option is refused with its location" unknown_rejected

config_set
cat >> "$CFG/kernel/Kconfig.debug" <<'END'
config NEW_OPTION
    bool "Additional option"
END
missing_help() {
    if make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/help.log" 2>&1; then return 1; fi
    grep -q 'kernel/Kconfig.debug:.*NEW_OPTION.*help' "$CFG/help.log"
}
check_that "an option without help is refused with its location" missing_help

config_set
make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/first.log" 2>&1
(cd "$CFG" && python3 scripts/kconfig.py setconfig KLOG_CONSOLE_LEVEL=1 --build build)
cat >> "$CFG/kernel/Kconfig.debug" <<'END'
config NEW_OPTION
    bool "Additional option"
    default y
    help
      Check olddefconfig fills in the new default.
END
old_values() {
    make -s -C "$CFG" olddefconfig > "$CFG/old.log" 2>&1 &&
        grep -qx 'CONFIG_NEW_OPTION=y' "$CFG/build/.config" &&
        grep -qx 'CONFIG_KLOG_CONSOLE_LEVEL=1' "$CFG/build/.config" &&
        grep -qx 'CONFIG_NEW_OPTION := y' "$CFG/build/config/auto.conf"
}
check_that "olddefconfig keeps settings and adds new defaults" old_values

config_set
make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/first.log" 2>&1
printf 'CONFIG_UNRECOGNIZED=y\n' >> "$CFG/build/.config"
recover_config() {
    if make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/bad.log" 2>&1; then return 1; fi
    make -s -C "$CFG" defconfig > "$CFG/reset.log" 2>&1 &&
        make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/recovered.log" 2>&1 &&
        ! grep -q '^CONFIG_UNRECOGNIZED=' "$CFG/build/.config"
}
check_that "defconfig recovers a broken local config" recover_config

config_set
make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/first.log" 2>&1
reject_range() {
    if (cd "$CFG" && python3 scripts/kconfig.py setconfig KLOG_CONSOLE_LEVEL=9 --build build) > "$CFG/range.log" 2>&1; then return 1; fi
    sed -i 's/^CONFIG_KLOG_CONSOLE_LEVEL=.*/CONFIG_KLOG_CONSOLE_LEVEL=9/' "$CFG/build/.config"
    if make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/range.log" 2>&1; then return 1; fi
    grep -q 'KLOG_CONSOLE_LEVEL' "$CFG/range.log"
}
check_that "out-of-range selections are rejected" reject_range

config_set
make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/first.log" 2>&1
repair_side_output() {
    rm -f "$CFG/build/config/autoconf.h"
    make -s -C "$CFG" build/config/rorthox-config.h > "$CFG/repair.log" 2>&1 &&
        test -f "$CFG/build/config/autoconf.h"
}
check_that "missing autoconf.h is rebuilt" repair_side_output
check_that "unrelated CONFIG_SITE environment variable is accepted" \
    env CONFIG_SITE=/usr/share/site/config.site make -s -C "$CFG" build/config/rorthox-config.h

config_set
make -s -C "$CFG" PROFILE=release out/release/build/config/rorthox-config.h > "$CFG/release-first.log" 2>&1
release_is_closed() {
    printf 'CONFIG_DEBUGCON=y\nCONFIG_TEST_HOOKS=y\n' > "$CFG/out/release/build/.config"
    touch -d '+2 seconds' "$CFG/out/release/build/.config"
    KCONFIG_AUTOHEADER_HEADER='#define CONFIG_TEST_HOOKS 1' \
        KCONFIG_CONFIG_HEADER='# CONFIG_TEST_HOOKS is not set' \
        make -s -C "$CFG" PROFILE=release out/release/build/config/rorthox-config.h > "$CFG/release.log" 2>&1 &&
        ! grep -q '^CONFIG_TEST_HOOKS=y' "$CFG/out/release/build/.config" &&
        ! grep -q '^#define CONFIG_TEST_HOOKS ' "$CFG/out/release/build/config/autoconf.h" &&
        make -s -C "$CFG" PROFILE=release out/release/build/config/rorthox-config.h > "$CFG/release.log" 2>&1
}
check_that "release ignores local test hooks and environment headers" release_is_closed
make -s -C "$CFG" PROFILE=release out/release/build/config/rorthox-config.env > "$CFG/release-env.log" 2>&1
check_that "release exports -O2 to programs and kernel" \
    grep -qx 'RORTHOX_OPT_LEVEL=2' "$CFG/out/release/build/config/rorthox-config.env"
check_that "release selects the performance compiler choice" \
    grep -qx 'CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE=y' "$CFG/out/release/build/.config"

config_set
cp -a kernel "$CFG/kernel-copy"
cp -a "$CFG/kernel-copy/." "$CFG/kernel/"
rm -rf "$CFG/kernel-copy"
make -s -C "$CFG" build/klog/klog.o > "$CFG/first.log" 2>&1
original_object=$(sha256sum "$CFG/build/klog/klog.o" | cut -d' ' -f1)
set_level() {
    (cd "$CFG" && python3 scripts/kconfig.py setconfig KLOG_CONSOLE_LEVEL=3 --build build) &&
        make -s -C "$CFG" build/klog/klog.o build/config/rorthox-config.env > "$CFG/level.log" 2>&1 &&
        grep -qx 'KLOG_CONSOLE_LEVEL=3' "$CFG/build/config/rorthox-config.env" &&
        grep -qx '#define CONFIG_KLOG_CONSOLE_LEVEL 3' "$CFG/build/config/autoconf.h" &&
        test "$(sha256sum "$CFG/build/klog/klog.o" | cut -d' ' -f1)" != "$original_object"
}
check_that "a local level selection rebuilds klog.o and updates the environment" set_level

newer_defconfig() {
    printf 'CONFIG_DEBUGCON=y\nCONFIG_KLOG_CONSOLE_LEVEL=1\n' > "$CFG/configs/test_defconfig"
    touch -r "$CFG/build/.config" "$CFG/configs/test_defconfig"
    touch -d '+2 seconds' "$CFG/configs/test_defconfig"
    make -s -C "$CFG" build/config/rorthox-config.env > "$CFG/newer.log" 2>&1 &&
        grep -qx 'KLOG_CONSOLE_LEVEL=1' "$CFG/build/config/rorthox-config.env" &&
        grep -qx 'CONFIG_DEBUGCON=y' "$CFG/build/.config"
}
check_that "a newer defconfig replaces local edits" newer_defconfig

tap_end kconfig
