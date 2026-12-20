#!/usr/bin/env bash
#
# Ending a process must never leave it half destroyed, and must give back everything it had.
#
# Host check (scripts/tests/host/process-exit.c): the real kernel/task/process.c, task.c,
# loader/formats/elfloader.c and isr80h/process.c, built with the host C compiler on the
# stand-ins of scripts/tests/host/process-host.c, end a child (blank.elf, and a flat binary)
# that has arguments, an allocation and open files:
# - with an invalid file type, process_terminate fails before it changes anything (task, page
#   directory, user mappings, allocations, open files, slots, keyboard process, heap), and the
#   process ends normally once the type is put back;
# - process_terminate (the fault path) and syscall 9 (exit) give back the whole heap, destroy the
#   page directory before any memory it maps, and syscall 9 runs the caller next;
# - syscall 9 with a status logs "# exit <status> <path>" before "# end <path>"; a fault logs no "# exit";
# - syscall 9 with an invalid file type stops the kernel (PANIC) with nothing changed;
# - when revoking an allocation fails, at exit or while a launch gives back its argument copies,
#   the allocation is still freed once the page directory is gone;
# - a child started with spawn leaves {pid, status} with its live parent, in a ring of one record per
#   process slot that drops the oldest; wait (syscall 40) takes a record once, keeps the rest in
#   order and refuses what is not a waitable child of the caller; a blocking wait that another child's
#   end wakes waits on; children of 6/7 and children whose parent ended leave none, and a new process
#   that gets an ended parent's pid inherits neither its children nor the keyboard they took from it;
#   the keyboard goes back to the process it was taken from.
# - consoles: a program is on its starter's console and takes only that console's keys; when it
#   ends they go back on that console, to the console's leader once the giver has ended, and to
#   nobody once the leader has ended too; another console's owner never changes.
# - process_list (syscall 41) lists the live processes in slot order with their pid, parent,
#   console, state, keyboard and leader flags and file name, writes whole entries only and writes
#   nothing when it refuses a size or a buffer.
# - kill (syscall 42, process_kill): what it changes for a target whose task is runnable, sleeping, waiting for a key,
#   blocked on its own child wait, blocked on another queue (a disk or filesystem lock wait), exiting or without a
#   task; a kill that meets a process closing its files; the syscall's -ESRCH and -EPERM; a wait that a kill ends.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

BLANK_ELF=programs/blank/build/blank.elf
host_begin process-exit "$BLANK_ELF"
host_check process-exit -rdynamic -Wl,--wrap=PANIC -- \
    scripts/tests/host/process-exit.c scripts/tests/host/process-host.c scripts/tests/host/kalloc.c \
    kernel/isr80h/process.c kernel/task/process.c kernel/task/task.c kernel/loader/formats/elfloader.c \
    kernel/klog/protocol.c kernel/string/string.c kernel/memory/memory.c -- "$BLANK_ELF"
check "host check: every case passed" "$HOST_LOG" "process-exit host check: 0 of"
check "host check: the kill cases ran" "$HOST_LOG" "process-exit: kill cases run" line
host_end
