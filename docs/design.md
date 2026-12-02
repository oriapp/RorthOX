# Design

## Syscall table

`include/rorthox/syscalls.tbl` defines the ABI numbers, profiles, failure values and
signatures. `scripts/gen-syscalls.py` validates it and writes the C and NASM number
headers used by the build, and the kernel's handler header. Number gaps and duplicates fail the build; old numbers
are not reused. This follows the table-driven scheme used by Linux
(`arch/x86/entry/syscalls/syscall_32.tbl`) and FreeBSD (`syscalls.master`).

## Syscall handlers

Each handler is written with a `SYSCALL_DEFINEn` macro (`kernel/isr80h/syscall.h`),
for example `SYSCALL_DEFINE2(file_open, struct user_ptr, path, int, mode)`. The macro
defines `sys_file_open(path, mode)` and the entry the dispatch table calls, which reads
the arguments from the caller's stack and returns the row's failure value when it
can't. The header gen-syscalls.py writes declares every handler from its table row, so a
handler whose argument count or types differ from the table doesn't compile, and
`kernel/isr80h/isr80h.c` builds the dispatch table from that header's list. A number
past the table, or a row without a handler, returns 0. This is the scheme of Linux's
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
