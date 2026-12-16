# Design

RorthOX is a learning OS, so the kernel is written the way larger kernels are written: one
source for each fact, and the compiler or the build refuses a mistake before a test has to.
Each section below names one idiom, where it lives and the Linux or FreeBSD code it
follows where there is one.

## Adding a syscall

1. Append a row to `include/rorthox/syscalls.tbl`: the next free number, the name, the
   profile, the value returned when the arguments can't be read, the user function name,
   the C signature and a one-line description. Numbers are never reused.
2. Write the handler with `SYSCALL_DEFINEn` in `kernel/isr80h/`. Its argument count and
   types must match the row, or it doesn't compile; an `all` or `test` row with no handler fails to link.
3. Add a test that checks the result the syscall returns, through the user wrapper the
   table produced.
4. Run `make syscall-docs` to refresh [the syscall reference](syscalls.md);
   `syscall-table` fails when the committed copy is stale.

## Syscall table

`include/rorthox/syscalls.tbl` defines the ABI numbers, profiles, failure values and
signatures. `scripts/gen-syscalls.py` validates it and writes the C and NASM number
headers used by the build, and the kernel's handler header. Number gaps and duplicates fail the build; old numbers
are not reused. This follows the table-driven scheme used by Linux
(`arch/x86/entry/syscalls/syscall_32.tbl`) and FreeBSD (`syscalls.master`).

## Syscall handlers

Each handler is written with a `SYSCALL_DEFINEn` macro (`kernel/isr80h/syscall.h`),
for example `SYSCALL_DEFINE2(file_open, struct user_ptr, path, int, mode)`. The macro
defines `sys_file_open(path, mode)` and the entry the dispatch table calls, which takes
the arguments from a `struct syscall_args`; `syscall_dispatch()` fills it from the
caller's stack and returns the row's failure value when it can't. The header
gen-syscalls.py writes declares every handler from its table row, so a
handler whose argument count or types differ from the table doesn't compile, and
`kernel/isr80h/isr80h.c` builds the dispatch table from that header's list. A number
past the table, or a retired row (profile `none`), returns 0. This is the scheme of Linux's
`SYSCALL_DEFINEn` (`include/linux/syscalls.h`) and its table-built `sys_call_table`.

## User syscall wrappers

The syscall table also generates the user declarations and NASM entry wrappers.
Each wrapper pushes its arguments last-to-first so the first argument is the first
stack word read by the handler. For calls without arguments the wrapper keeps the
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
typed argument: its `SYSCALL_DEFINEn` turns the stack word into a `struct user_ptr`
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
`kernel/idt/idt.c`. This is Linux's `static const struct file_operations` and its
`ARRAY_SIZE` (`include/linux/array_size.h`).

## Syscall results

A handler that returns gives its value to the caller through the saved frame:
`isr80h_handler` (`kernel/idt/idt.c`) stores it in `frame->eax` before switching back to the
program's page directory, and `isr80h_wrapper` restores eax from the frame on the way
out. No global holds the result in between. A handler that doesn't return (`exit`, a
sleep that waits, a program start) leaves through the scheduler, so the frame is never
written for a task that isn't the one that entered. The rule is written in
`kernel/isr80h/syscall.h` with the handler context: a handler runs with interrupts off, on
the kernel page directory and the TSS stack, and never blocks. Linux does the same: the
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
allocates, paging before the first task, the FPU before the first task switch. Both boot
paths (the boot sector and GRUB) reach it through the same `kernel_boot_init`, and no step enables
interrupts: the first IRQ arrives at the `iret` into the shell. When you add a step, put it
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

## Left out on purpose

Each of these fits better later, when something needs it:

- **Initcalls** (Linux's `__initcall` levels): one explicit list is easier to read with a
  dozen steps. Reconsider for drivers if there are many.
- **A device model** (block device ops, a console list): logging and the interrupt-driven
  disk will show what they need. Building them now would be guessing.
- **Linked lists with `container_of`, wait queues**: the task list and the FAT descriptor list are the only lists with
  removals. They arrive with the first wait queue.
- **Splitting the VFS into volume and per-file operations**: the old and the byte-level
  calls return different results, so it is done together with relative paths.
- **Renaming `kernel/isr80h` or moving code under `arch/`**: do it once, together.
- **`-EFAULT` and POSIX error numbers**: they would change results programs already see.
- **Syscall tracing, a syscall fuzzer**: they need a debug build
  profile; the table already gives them the names and argument counts.
- **Arguments in registers instead of the stack, `-ENOSYS` for unknown numbers**: both
  change the syscall ABI, so they need a deliberate decision.
