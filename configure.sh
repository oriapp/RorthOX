#!/usr/bin/env bash
#
# Builds an i686-elf or x86_64-elf cross toolchain (binutils + GCC, C only),
# following https://wiki.osdev.org/GCC_Cross-Compiler.
#
# Install the system packages first (this is the only step that needs sudo):
#
#   sudo apt-get install -y build-essential bison flex libgmp3-dev libmpc-dev libmpfr-dev texinfo curl xz-utils nasm qemu-system-x86 mtools dosfstools python3 python3-kconfiglib
#
# Optional BIOS-only GRUB ISO packages (do not install grub-pc):
#   sudo apt-get install -y grub-common grub-pc-bin xorriso mtools
#
# Run ./configure.sh --check to list missing OS build/test tools without building.
# Run ./configure.sh (no sudo) to check tools and build the cross toolchain.
# Use --toolchain-only to build only the cross toolchain (no OS tool check).
# And add the toolchain to your PATH:   export PATH="$HOME/opt/cross/bin:$PATH"
#
# Environment overrides: CROSS_TARGET (i686-elf or x86_64-elf), PREFIX (install dir),
# SRC_DIR (download/build parent), JOBS (parallel make jobs), GNU_MIRROR,
# FORCE=1 (rebuild even if installed). An unrelated exported TARGET is ignored.

set -euo pipefail

case "${1:-}" in
    '') mode=default ;;
    --check|--toolchain-only)
        [ "$#" -eq 1 ] || { printf 'usage: %s [--check | --toolchain-only]\n' "$0" >&2; exit 2; }
        mode="$1" ;;
    *) printf 'usage: %s [--check | --toolchain-only]\n' "$0" >&2; exit 2 ;;
esac

CROSS_TARGET="${CROSS_TARGET:-i686-elf}"
case "$CROSS_TARGET" in
    i686-elf|x86_64-elf) ;;
    *) printf 'error: unsupported target: %s\n' "$CROSS_TARGET" >&2; exit 1 ;;
esac
BINUTILS_VERSION=2.42
GCC_VERSION=13.2.0
# sha256 of the official tarballs (GPG signatures verified against gnu-keyring.gpg).
BINUTILS_SHA256=f6e4d41fd5fc778b06b7891457b3620da5ecea1006c6a4a41ae998109f85a800
GCC_SHA256=e275e76442a6067341a27f04c5c6b83d8613144004c0413528863dc6b5c743da

PREFIX="${PREFIX:-$HOME/opt/cross}"
SRC_DIR="${SRC_DIR:-$HOME/src/rorthox-toolchain}/$CROSS_TARGET"
JOBS="${JOBS:-$(nproc)}"
GNU_MIRROR="${GNU_MIRROR:-https://ftp.gnu.org/gnu}"

export PATH="$PREFIX/bin:$PATH"

log() { printf '\n==> %s\n' "$*"; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

missing=()

check_host_tools() {
    local tool
    for tool in gcc g++ make bison flex makeinfo tar xz sha256sum curl; do
        command -v "$tool" >/dev/null 2>&1 || missing+=("$tool")
    done
    if command -v gcc >/dev/null 2>&1 &&
       ! gcc -E -x c - >/dev/null 2>&1 <<'HEADERS'
#include <gmp.h>
#include <mpfr.h>
#include <mpc.h>
HEADERS
    then
        missing+=("libgmp-libmpfr-libmpc-dev")
    fi
}

check_os_tools() {
    local tool
    for tool in make gcc python3 nasm mcopy mmd mattrib fsck.fat qemu-system-i386; do
        command -v "$tool" >/dev/null 2>&1 || missing+=("$tool")
    done
    if ! command -v python3 >/dev/null 2>&1 ||
       ! PYTHONDONTWRITEBYTECODE=1 python3 -c 'import kconfiglib; assert kconfiglib.VERSION[0] == 14' >/dev/null 2>&1; then
        missing+=(kconfiglib)
    fi
    if [ "$mode" = --check ] && ! command -v "$CROSS_TARGET-gcc" >/dev/null 2>&1; then
        missing+=("$CROSS_TARGET-gcc")
    fi
}

# Read the install command from the header rather than keeping a second copy.
print_apt_line() {
    local line
    while IFS= read -r line; do
        case "$line" in
            '#   sudo apt-get install -y '*) printf '%s\n' "${line#\#   }"; return ;;
        esac
    done < "${BASH_SOURCE[0]}"
}

note_iso_tools() {
    local script="$(dirname "${BASH_SOURCE[0]}")/scripts/check-iso-tools.sh" output
    if [ -f "$script" ]; then
        if output="$(bash "$script" 2>&1)"; then
            :
        elif [ "$?" -eq 77 ]; then
            printf 'note: optional ISO tools unavailable; %s\n' "${output##*$'\n'}"
        fi
    fi
}

report_missing() {
    local tool unique=()
    local -A seen=()
    for tool in "${missing[@]}"; do
        if [ -z "${seen[$tool]+x}" ]; then
            unique+=("$tool")
            seen[$tool]=1
        fi
    done
    if [ "${#unique[@]}" -ne 0 ]; then
        printf 'missing: %s\n' "${unique[*]}"
        print_apt_line
        if [ "$mode" = --check ] && ! command -v "$CROSS_TARGET-gcc" >/dev/null 2>&1; then
            printf './configure.sh builds %s-gcc\n' "$CROSS_TARGET"
        fi
        return 1
    fi
}

# fetch <url> <file> <sha256>
fetch() {
    local url="$1" file="$2" sum="$3"
    if [ ! -f "$file" ]; then
        log "Downloading $file"
        curl -fL --retry 3 -o "$file.part" "$url"
        mv "$file.part" "$file"
    fi
    echo "$sum  $file" | sha256sum -c - || die "checksum mismatch for $file (delete it and retry)"
}

build_binutils() {
    log "Building binutils $BINUTILS_VERSION"
    fetch "$GNU_MIRROR/binutils/binutils-$BINUTILS_VERSION.tar.xz" \
          "binutils-$BINUTILS_VERSION.tar.xz" "$BINUTILS_SHA256"
    rm -rf "binutils-$BINUTILS_VERSION" build-binutils
    tar -xf "binutils-$BINUTILS_VERSION.tar.xz"
    mkdir build-binutils
    (
        cd build-binutils
        "../binutils-$BINUTILS_VERSION/configure" --target="$CROSS_TARGET" --prefix="$PREFIX" \
            --with-sysroot --disable-nls --disable-werror
        make -j"$JOBS"
        make install
    )
}

build_gcc() {
    log "Building GCC $GCC_VERSION"
    command -v "$CROSS_TARGET-as" >/dev/null || die "$CROSS_TARGET-as is not in PATH; binutils must be installed first"
    fetch "$GNU_MIRROR/gcc/gcc-$GCC_VERSION/gcc-$GCC_VERSION.tar.xz" \
          "gcc-$GCC_VERSION.tar.xz" "$GCC_SHA256"
    rm -rf "gcc-$GCC_VERSION" build-gcc
    tar -xf "gcc-$GCC_VERSION.tar.xz"
    mkdir build-gcc
    (
        cd build-gcc
        "../gcc-$GCC_VERSION/configure" --target="$CROSS_TARGET" --prefix="$PREFIX" \
            --disable-nls --enable-languages=c --without-headers
        make -j"$JOBS" all-gcc all-target-libgcc
        make install-gcc install-target-libgcc
    )
}

main() {
    if [ "$mode" != --check ]; then
        check_host_tools
    fi
    if [ "$mode" != --toolchain-only ]; then
        check_os_tools
    fi
    if ! report_missing; then
        [ "$mode" = --toolchain-only ] || note_iso_tools
        return 1
    fi
    [ "$mode" = --toolchain-only ] || note_iso_tools
    if [ "$mode" = --check ]; then
        return 0
    fi
    mkdir -p "$SRC_DIR" "$PREFIX"
    cd "$SRC_DIR"

    if [ "${FORCE:-0}" != 1 ] && [ -x "$PREFIX/bin/$CROSS_TARGET-ld" ] &&
       "$PREFIX/bin/$CROSS_TARGET-ld" --version 2>/dev/null | head -n1 | grep -q " $BINUTILS_VERSION\$"; then
        log "binutils $BINUTILS_VERSION already installed in $PREFIX (FORCE=1 to rebuild)"
    else
        build_binutils
    fi

    if [ "${FORCE:-0}" != 1 ] && [ -x "$PREFIX/bin/$CROSS_TARGET-gcc" ] &&
       [ "$("$PREFIX/bin/$CROSS_TARGET-gcc" -dumpfullversion -dumpversion 2>/dev/null)" = "$GCC_VERSION" ]; then
        log "GCC $GCC_VERSION already installed in $PREFIX (FORCE=1 to rebuild)"
    else
        build_gcc
    fi

    log "Done"
    "$CROSS_TARGET-gcc" --version | head -n1
    "$CROSS_TARGET-ld" --version | head -n1
    echo
    echo "Add the toolchain to your PATH (e.g. in ~/.bashrc):"
    echo "  export PATH=\"$PREFIX/bin:\$PATH\""
}

main "$@"
