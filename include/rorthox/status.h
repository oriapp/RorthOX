// Written by scripts/gen-errors.py from include/rorthox/errors.tbl. Do not edit.
#ifndef RORTHOX_STATUS_H
#define RORTHOX_STATUS_H

#define RORTHOX_ALL_OK 0
#define EIO 1        // input/output error
#define EINVARG 2    // invalid argument
#define ENOMEM 3     // out of memory
#define EBADPATH 4   // bad path
#define EFSNOTUS 5   // no filesystem claims the disk
#define ERDONLY 6    // read-only
#define EUNIMP 7     // not implemented
#define EISTKN 8     // already taken
#define EINFORMAT 9  // unknown file format
#define ENOENT 10    // no such file or directory
#define EBADF 11     // bad file handle
#define ENOSPC 12    // no space left on the disk
#define EMFILE 13    // too many open files
#define EFBIG 14     // file too large
#define ENOSYS 15    // no such syscall
#define EPERM 16     // operation not permitted
#define ENOTDIR 17   // not a directory
#define ECHILD 18    // no such child process
#define EFAULT 19    // bad address
#define ERANGE 20    // buffer too small for the result
#define EEXIST 21    // already exists
#define EISDIR 22    // is a directory
#define ENOTEMPTY 23 // directory not empty
#define ESRCH 24     // no such process
#define EINTR 25     // interrupted

#endif
