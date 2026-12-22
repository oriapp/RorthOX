# Design

RorthOX is a learning OS, so the kernel is written the way larger kernels are written: one
source for each fact, and the compiler or the build refuses a mistake before a test has to.
Each section below names one idiom, where it lives and the Linux or FreeBSD code it
follows where there is one.

## Adding a syscall

1. Append a row to `include/rorthox/syscalls.tbl`: the next free number, the name, the
   profile, the user function name, the C signature (at most six arguments, an annotation on
   every user pointer) and a one-line description. Numbers are never reused.
2. Write the handler with `SYSCALL_DEFINEn` in `kernel/isr80h/`. Its argument count and
   types must match the row, or it doesn't compile; a row the build has (`all`, or an option it
   turns on) with no handler fails to link.
3. Add a test that checks the result the syscall returns, through the user wrapper the
   table produced.
4. Run `make syscall-docs` to refresh [the syscall reference](syscalls.md);
   `syscall-table` fails when the committed copy is stale.

## Syscall table

`include/rorthox/syscalls.tbl` defines the ABI numbers, profiles and
signatures. `scripts/gen-syscalls.py` validates it and writes the C and NASM number
headers used by the build, and the kernel's handler header. Number gaps and duplicates fail the build; old numbers
are not reused. This follows the table-driven scheme used by Linux
(`arch/x86/entry/syscalls/syscall_32.tbl`) and FreeBSD (`syscalls.master`).

## Syscall handlers

Each handler is written with a `SYSCALL_DEFINEn` macro (`kernel/isr80h/syscall.h`),
for example `SYSCALL_DEFINE2(file_open, struct user_ptr, path, int, mode)`. The macro
defines `sys_file_open(path, mode)` and the entry the dispatch table calls, which takes
the arguments from a `struct syscall_args`; `isr80h_handler` fills it from the caller's
registers through `arch_syscall_args()` (see "Syscall ABI"), so an argument can't fail to
arrive. The header
gen-syscalls.py writes declares every handler from its table row, so a
handler whose argument count or types differ from the table doesn't compile, and
`kernel/isr80h/isr80h.c` builds the dispatch table from that header's list. A number
past the table, or a row this build leaves out (a `TEST_HOOKS` row in release, or a retired row with
profile `none`), returns `-ENOSYS`. This is the scheme of Linux's
`SYSCALL_DEFINEn` (`include/linux/syscalls.h`) and its table-built `sys_call_table`.

## User syscall wrappers

The syscall table also generates the user declarations and NASM entry wrappers.
Each wrapper loads its arguments from the C stack into the syscall registers, the
first into `ebx`, and saves the ones C expects back (`ebx`, `esi`, `edi`, `ebp`). For
calls without arguments the wrapper keeps the
same six instructions as the original hand-written code. The table descriptions
also generate the [syscall reference](syscalls.md), checked against the committed
copy by `syscall-table`. This follows glibc, which builds its syscall stubs from a list
(`make-syscalls.sh`); here the same table row also supplies the declaration
and the reference.

## Typed user pointers

A syscall argument that holds an address in the program's memory is a
`struct user_ptr` (`kernel/task/task.h`), not a `uint32_t` or a `void *`. The kernel
reaches its bytes only through the checked copies in `kernel/task/task.c`
(`task_copy_from_user`, `task_copy_to_user`, `task_validate_user_span`,
`task_copy_path_from_user`, `task_copy_string_from_user`). Because it is a struct,
the compiler refuses to dereference it, to pass it where a count or a kernel pointer
is expected, or to swap the two pointer arguments of a copy. A handler gets it as a
typed argument: its `SYSCALL_DEFINEn` turns the argument word into a `struct user_ptr`
before the handler runs (raw pointer fields use `user_ptr_from_word()`, which takes a
`uint32_t`, so a pointer can't be passed by mistake).
`.addr` is a public field, but only `kernel/task/task.c` and the one commented
`process_free` call in `kernel/isr80h/heap.c` read it.

`struct user_ptr` covers top-level syscall arguments. Pointer fields inside copied
ABI structs (`command_argument.next`, `process_arguments.argv`) stay raw and are only
zeroed, followed through the copy functions, or written. There is no arithmetic
helper: a caller that steps through a user structure needs one that refuses to wrap.
This is the job Linux gives its `__user` mark (checked by sparse) and FreeBSD its
`copyin`/`copyout`; here the compiler checks it without extra tools.

## Const tables and named constants

A filesystem is a `static const struct filesystem` filled with designated initialisers,
name included (`fat16_fs` in `kernel/fs/fat/fat16.c`); the VFS and every disk and file
descriptor only hold `const struct filesystem *`, so nothing changes the table at run time.
`file_unlink`, `file_mkdir` and `file_rmdir` share one helper in `kernel/fs/file.c` that
parses the path, finds the disk and runs the operation. Array lengths come from
`ARRAY_SIZE` (`kernel/kernel.h`), the 8259 end-of-interrupt from named ports in
`kernel/arch/x86/idt/pic.c`. This is Linux's `static const struct file_operations` and its
`ARRAY_SIZE` (`include/linux/array_size.h`).

## Syscall ABI

The number and the arguments travel in registers, the way Linux passes them
(syscall(2), "Architecture calling conventions"). The generic code sees only
`struct syscall_args` (`kernel/isr80h/syscall.h`): the number and up to six argument
words. One per-architecture file fills it from the interrupt frame and puts the result
back, `kernel/arch/i686/syscall.c` (`arch_syscall_args`, `arch_syscall_set_return`); it is
the only code that names the registers.

| arch | instruction | number | arguments 1-6 | result | state |
| --- | --- | --- | --- | --- | --- |
| i686 | `int 0x80` | `eax` | `ebx`, `ecx`, `edx`, `esi`, `edi`, `ebp` | `eax` | built |
| x86-64 | `syscall` | `rax` | `rdi`, `rsi`, `rdx`, `r10`, `r8`, `r9` | `rax` | planned; `r10` because `syscall` takes `rcx` (and `r11`) |
| arm64 | `svc #0` | `x8` | `x0`-`x5` | `x0` | not planned yet |
| RISC-V | `ecall` | `a7` | `a0`-`a5` | `a0` | not planned yet |

On i686 every general register but `eax` comes back as it was, on both ways out:
`isr80h_wrapper`'s `popad` from the frame, or `task_return` from the registers saved at
entry (a sleep that waited, a program start). The data selectors come back as the user
data selector. From ring 3, `int` changes no general register but `esp`: the CPU loads
`esp` from the TSS and saves the user's `ss:esp` in its frame (Intel SDM Vol. 3A 6.12.1).
The other seven are untouched, and the wrapper's `pushad` holds them. The kernel never
reads the user stack to get an
argument: a bad `esp` can't make a syscall fail, and user memory is touched only through
the checked copies, for what a `struct user_ptr` argument points at.

Before, the wrappers pushed the arguments and the kernel copied them from the user
stack, one checked word at a time (the way xv6's `argint` reads them). That needed a
failure value per syscall for an argument it couldn't read; registers can't fail.

## Syscall results

A handler that returns gives its value to the caller through the saved frame:
`isr80h_handler` (`kernel/interrupt/interrupt.c`) stores it with `arch_syscall_set_return()` (the frame's
`eax` on i686) before switching back to the
program's page directory, and `isr80h_wrapper` restores eax from the frame on the way
out. No global holds the result in between. A handler that doesn't return (`exit`, a
sleep or key wait that waits, a program start) leaves through the scheduler, so the frame is never
written for a task that isn't the one that entered. A waiting task's result goes into its
saved registers through `arch_task_set_return()` before it can run again (0 for a sleep, the
key for a key wait). The rule is written in
`kernel/isr80h/syscall.h` with the handler context: a handler runs with interrupts off, on
the kernel page directory and the calling task's kernel stack, and may block inside the kernel
(on the filesystem lock or the disk): it then goes on where it stopped, on its own stack, and
the frame is still its own. Linux does the same: the
return value goes into `pt_regs->ax`.

## Errors in pointers

A function that returns a pointer can return an error instead: `ERR_PTR(-EIO)`,
`IS_ERR()` and `PTR_ERR()` in `kernel/include/kernel/err.h`. Only the top 4095 addresses
count as errors, so `NULL` and every real pointer are not. Never use `IS_ERR()` on a
word that comes from user space; those go through `struct user_ptr`. This is Linux's
`include/linux/err.h`.

## Boot order

`kernel_main` (`kernel/kernel.c`) is a list of init calls, and each line says what it
needs and why it sits there: the terminal first so `panic()` can print, `gdt_init()`
before `tss_init()` because `ltr` needs the GDT slot, the IDT right after the GDT so a
fault from then on reaches the panic report, the heap before everything that
allocates, paging before the first task, the FPU before the first task switch.
Subsystems that only need the heap (the PIT, filesystems, keyboard and disk) register
an initcall instead, and `do_initcalls()` runs them right after the heap, level by
level ([docs/build.md](build.md#initcalls)). Both boot
paths (the boot sector and GRUB) reach it through the same `kernel_boot_init`, and no step enables
interrupts: the first IRQ arrives at the `iret` into the shell. The disk switches to IRQ 14
(`disk_enable_interrupts()`) only right before that `iret`, after the last disk read of the boot (the
shell load), so every boot read polls. When you add a step, put it
where its needs are met and write the need next to it.

Rules the kernel relies on are checked with `KASSERT()` and `BUG_ON()`
(`kernel/include/kernel/assert.h`), in every build: a failed check panics with the
expression, file and line.

## Kernel log

`klog(level, subsys, fmt, ...)` (`kernel/include/kernel/klog.h`, `kernel/klog/klog.c`)
writes one line, `<E|W|I|D> [<ticks>] <subsys>: <text>`, with the PIT tick count since
boot. Use `klog_err`, `klog_warn`, `klog_info` and `klog_debug`; debug lines are compiled in
only with `CONFIG_KLOG_DEBUG` (debug and test builds). The format is the kernel's bounded
`vsnprintf`, and the compiler checks it (`format(printf)`, `-Wformat-security`): pass text
as an argument, `klog_info("proc", "%s", path)`, never as the format. A line is at most 160
bytes; a longer one is cut and ends in `...`. After formatting, every byte outside
0x20..0x7E becomes `?`, so a program's path can't start a line of its own or send escapes.
The text after the subsystem can still hold program text (a path is put last), so a
reader matches a line by its start, not by a search inside it.

Every line goes into a 16 KiB ring in `.bss` that keeps the newest whole lines;
`klog_copy()` reads it with a cursor (a byte count since boot) and starts again at the
oldest line when the cursor fell behind. Lines at or above the console level also go to
the consoles (debugcon, serial). The level starts at `KLOG_CONSOLE_LEVEL` in `config.mk`
(debug in the debug build, info in test and release). Protocol lines (`# end`, `# ready`,
syscall 26) are not log lines: they go to the consoles raw and never into the ring.

Programs read the ring through syscall 28 (`klog_read`, `dmesg.elf`) with a cursor they
keep, so any program can read every line. Keep it that way: klog records at most the
path a program passed to load or run (for any refused load, whatever text it is), never
its other arguments, file data or the contents of user buffers.

klog runs with IF=0 like the rest of the kernel and asserts it, so the ring needs no lock.
A klog called while one is running (from a console that logs) goes to the
consoles only. Don't log per interrupt: an IRQ callback logs at most once per event, like
the keyboard's "queue full". This is Linux's `printk` with its console list and log
buffer, without the lockless parts.

## Interrupts and locks

The kernel runs with interrupts off. They are on only in ring 3 and in the
`sti; hlt; cli` window of the idle loop. With one CPU and no preemption
inside the kernel, code that never blocks needs no lock: turning interrupts
off makes each heap, task list, keyboard queue, console or paging change
atomic, so there are no spinlocks. An interrupt callback never blocks, never
frees a task and never does disk I/O (a disk wait inside one panics). A
callback that comes in during the idle loop runs on top of whatever task's
kernel stack the loop runs on (a blocked one, too), so it must not touch
what that task may be changing; today the timer only counts and wakes
sleeping and timed-out tasks, the keyboard queues a key, wakes the task that
waits for it and moves the LED update on, and IRQ 14 reads the drive's
status and wakes the task waiting for the disk (from ring 3 it also switches
to it).

The consoles and kills follow the same rule. The four consoles' text pages (`kernel/arch/x86/tty.c`)
change only with interrupts off and nothing there blocks, so there is no lock on them: Alt+F1 to Alt+F4 switch
the console on the screen inside the keyboard's IRQ callback, and a key goes to the keyboard owner of that console
(`process_give_keyboard` and the hand-back in `kernel/task/process.c`). Ctrl+C and `kill` (syscall 42) don't end
anything where they run: `process_kill` only sets `kill_pending` on the process and wakes it if it sleeps or waits
for a key or a child. The process then ends as itself, on its own kernel stack, the next time it enters or leaves
the kernel (`kernel/interrupt/interrupt.c`, `kernel/task/task.c`), so a task is still freed only from its own context. A task
inside a disk wait or holding `fs_lock` finishes that call first; the lock is never held when it ends.

Code that blocks takes the one lock the kernel has, the filesystem lock
(`fs_lock`/`fs_unlock` in `kernel/fs/file.c`). A disk wait blocks its task
(`task_block`) until IRQ 14 or the next tick, and other tasks run meanwhile,
so every public function in `file.c` that reaches a filesystem or the disk
takes the lock, and a program load holds it from the slot search to the
publish. A wait for a sector blocks before it reads the drive's status, so
interrupts come in once per sector and no tick is lost to a transfer's
sectors; when a tick came while the transferring task held the CPU, it gives
the other tasks one turn (`task_yield`: it stays runnable and runs again last
in the round, still holding the lock). It is recursive for its owner, a task that finds it taken waits on
a FIFO wait queue, and the release hands it to the first waiter, so a task
that calls again at once can't overtake them. While holding it a task blocks
only in a disk wait, which has a deadline, or yields, which comes back within
one round, so there is no deadlock; it never
returns to ring 3, exits or is freed with it (asserted). Like Linux's mutex,
but the owner is the task, and contention while the kernel boots (no task
yet) panics. Save-and-restore helpers
for the interrupt flag (`irq_save`, `irq_restore`) are added with their first
caller, because code without a caller is removed.

## Left out on purpose

Each of these fits better later, when something needs it:

- **A device model** (block device ops): logging and the interrupt-driven disk will show what
  they need. Building it now would be guessing. (The four consoles are a plain array of structs in `tty.c`.)
- **Linked lists with `container_of`**: the task list and the FAT descriptor list are the only lists with
  removals, and a wait queue (task.h) is a plain FIFO through `task->wait_next`, because a task waits on at most one.
- **Splitting the VFS into volume and per-file operations**: the old and the byte-level
  calls return different results. Relative paths didn't need it: `path_resolve` turns them into absolute text before
  the VFS sees them.
- **Renaming `kernel/isr80h` or moving code under `arch/`**: do it once, together.
