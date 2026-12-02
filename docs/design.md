# Design

## Syscall table

`include/rorthox/syscalls.tbl` defines the ABI numbers, profiles, failure values and
signatures. `scripts/gen-syscalls.py` validates it and writes the C and NASM number
headers used by the build. Number gaps and duplicates fail the build; old numbers
are not reused. This follows the table-driven generation used by Linux
(`arch/x86/entry/syscalls/syscall_32.tbl`) and FreeBSD (`syscalls.master`).
