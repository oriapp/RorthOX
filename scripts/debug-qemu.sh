#!/usr/bin/env bash
# Boot the debug image in QEMU for gdb (make debug, make replay-record, make replay). It never builds:
# make builds the debug profile first.
#
#   scripts/debug-qemu.sh [QEMU flags]            stop at the first instruction and wait for gdb
#   scripts/debug-qemu.sh --record [QEMU flags]   run and record everything (keys too) until QEMU ends
#   scripts/debug-qemu.sh --replay [QEMU flags]   replay that recording, stopped for gdb, which can step
#                                                 backwards (reverse-stepi, reverse-continue)
#
# Then, in a second terminal: gdb-multiarch -x scripts/gdb/rorthox.gdb
# QEMU runs under TCG, never KVM: under KVM a gdb breakpoint set at reset is a byte in guest memory
# that the boot sector overwrites when it loads the kernel, and record/replay needs TCG anyway.
# The kernel log on COM1 is printed in this terminal; debugcon (port 0xE9) goes to a file.
#
# A recording keeps a copy of the disk image and a QEMU overlay on it, so building again doesn't
# change what the replay sees. Typing during a replay does nothing: only the recorded keys come back.
# The replay must use the same QEMU flags as the recording.
#
# Under make debug a triple fault pauses QEMU (-action shutdown=pause) instead of ending it, so gdb
# still sees the CPU. A replay keeps ending: the recorded end of the run is a shutdown too.
#
# Env: GDB_PORT=1234 (on 127.0.0.1 only; rorthox.gdb reads it too)   DEBUG_GDB=<QEMU -gdb device>
#      instead of the port, e.g. unix:<path>,server=on,wait=off   DEBUG_IMAGE=out/debug/bin/os.bin
#      DEBUG_OUT=out/debug (the debugcon log, and replay/ with the recording)   QEMU_FLAGS="extra flags"
set -euo pipefail
cd "$(dirname "$0")/.."
mode=debug
case "${1:-}" in
    --record) mode=record; shift ;;
    --replay) mode=replay; shift ;;
esac
image=${DEBUG_IMAGE:-out/debug/bin/os.bin}
out=${DEBUG_OUT:-out/debug}
config=out/debug/build/config/rorthox-config.env
[ -f "$config" ] || { echo "missing $config: run 'make PROFILE=debug all' first" >&2; exit 2; }
. "$config"
gdb=${DEBUG_GDB:-tcp:127.0.0.1:${GDB_PORT:-1234}}
gdb_hint="${GDB_PORT:+GDB_PORT=$GDB_PORT }gdb-multiarch -x scripts/gdb/rorthox.gdb"
mkdir -p "$out"
replay_dir="$out/replay"

# The disk goes through blkreplay, which records when each disk request completes. Without it the
# disk's timing isn't in the recording and the replay goes its own way. A fixed icount shift: with
# shift=auto the kernel's ATA polls run out before a sector arrives (2^7 ns per instruction).
rr_args() {
    disk=(-net none -icount "shift=7,rr=$1,rrfile=$replay_dir/rr.bin,rrsnapshot=init"
        -drive "file=$replay_dir/disk.qcow2,if=none,id=img-direct"
        -drive driver=blkreplay,if=none,image=img-direct,id=img-rr
        -device ide-hd,drive=img-rr,bus=ide.0,unit=0)
}

case $mode in
    debug)
        [ -f "$image" ] || { echo "$image not found: run 'make PROFILE=debug all' first" >&2; exit 2; }
        disk=(-drive "file=$image,format=raw,index=0,media=disk")
        run=(-S -gdb "$gdb" -action shutdown=pause)
        log="$out/debugcon.log"
        echo "QEMU is waiting for gdb on $gdb. In another terminal: $gdb_hint" >&2
        ;;
    record)
        [ -f "$image" ] || { echo "$image not found: run 'make PROFILE=debug all' first" >&2; exit 2; }
        command -v qemu-img > /dev/null || { echo "qemu-img not found (package qemu-utils)" >&2; exit 2; }
        rm -rf "$replay_dir"
        mkdir -p "$replay_dir"
        cp "$image" "$replay_dir/disk.bin"
        # Snapshot "init" goes into the overlay at the start; the replay starts from it, and
        # reverse steps go back from it.
        qemu-img create -q -f qcow2 -b disk.bin -F raw "$replay_dir/disk.qcow2"
        rr_args record
        run=()
        log="$replay_dir/debugcon-record.log"
        echo "Recording to $replay_dir until QEMU ends (close the window or press Ctrl-C)." >&2
        ;;
    replay)
        [ -f "$replay_dir/rr.bin" ] && [ -f "$replay_dir/disk.qcow2" ] ||
            { echo "no recording in $replay_dir: run 'make replay-record' first" >&2; exit 2; }
        rr_args replay
        run=(-S -gdb "$gdb")
        log="$replay_dir/debugcon-replay.log"
        echo "QEMU replays $replay_dir and waits for gdb on $gdb. In another terminal: $gdb_hint" >&2
        ;;
esac
exec qemu-system-i386 -accel tcg -m "$QEMU_RAM_MIB" -no-reboot "${disk[@]}" ${run[@]+"${run[@]}"} \
    -serial stdio -debugcon "file:$log" ${QEMU_FLAGS:-} "$@"
