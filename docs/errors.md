# Error codes

Kernel functions and syscalls report an error as a negative number: `-ENOENT` is -10.
0 (`RORTHOX_ALL_OK`) is success. The table is `include/rorthox/errors.tbl`; `include/rorthox/status.h` and this page are written from it by `make error-docs`.
A number keeps its name for good (`include/rorthox/abi.lock`); new codes are appended.

| Number | Name | Meaning |
| ---: | --- | --- |
| 1 | `EIO` | input/output error |
| 2 | `EINVARG` | invalid argument |
| 3 | `ENOMEM` | out of memory |
| 4 | `EBADPATH` | bad path |
| 5 | `EFSNOTUS` | no filesystem claims the disk |
| 6 | `ERDONLY` | read-only |
| 7 | `EUNIMP` | not implemented |
| 8 | `EISTKN` | already taken |
| 9 | `EINFORMAT` | unknown file format |
| 10 | `ENOENT` | no such file or directory |
| 11 | `EBADF` | bad file handle |
| 12 | `ENOSPC` | no space left on the disk |
| 13 | `EMFILE` | too many open files |
| 14 | `EFBIG` | file too large |
| 15 | `ENOSYS` | no such syscall |
| 16 | `EPERM` | operation not permitted |
| 17 | `ENOTDIR` | not a directory |
| 18 | `ECHILD` | no such child process |
| 19 | `EFAULT` | bad address |
| 20 | `ERANGE` | buffer too small for the result |
| 21 | `EEXIST` | already exists |
| 22 | `EISDIR` | is a directory |
| 23 | `ENOTEMPTY` | directory not empty |
| 24 | `ESRCH` | no such process |
| 25 | `EINTR` | interrupted |
