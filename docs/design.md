# Design

## Syscall table

`include/rorthox/syscalls.tbl` defines the ABI numbers, profiles, failure values and
signatures. `scripts/gen-syscalls.py` validates it and writes the C and NASM number
headers used by the build. Number gaps and duplicates fail the build; old numbers
are not reused. This follows the table-driven generation used by Linux
(`arch/x86/entry/syscalls/syscall_32.tbl`) and FreeBSD (`syscalls.master`).

## Typed user pointers

A syscall argument that holds an address in the program's memory is a
`struct user_ptr` (`kernel/task/task.h`), not a `uint32_t` or a `void *`. The kernel
reaches its bytes only through the checked copies in `kernel/task/task.c`
(`task_copy_from_user`, `task_copy_to_user`, `task_validate_user_span`,
`task_copy_path_from_user`, `task_copy_string_from_user`). Because it is a struct,
the compiler refuses to dereference it, to pass it where a count or a kernel pointer
is expected, or to swap the two pointer arguments of a copy. The handlers in
`kernel/isr80h/` wrap the word they read from the user stack with `user_ptr_from_word()` right
after reading it; it takes a `uint32_t`, so a pointer can't be passed by mistake.
`.addr` is a public field, but only `kernel/task/task.c` and the one commented
`process_free` call in `kernel/isr80h/heap.c` read it.

`struct user_ptr` covers top-level syscall arguments. Pointer fields inside copied
ABI structs (`command_argument.next`, `process_arguments.argv`) stay raw and are only
zeroed, followed through the copy functions, or written. There is no arithmetic
helper: a caller that steps through a user structure needs one that refuses to wrap.
This is the job Linux gives its `__user` mark (checked by sparse) and FreeBSD its
`copyin`/`copyout`; here the compiler checks it without extra tools.
