#ifndef ISR80H_PLEDGE_H
#define ISR80H_PLEDGE_H

#include <stdint.h>

/*
 * The per-process syscall filter, in the style of OpenBSD's pledge(2). A process holds a set of
 * categories (struct process promises, RORTHOX_PLEDGE_* bits; each syscall's category is a column
 * of include/rorthox/syscalls.tbl). Syscall 30 only narrows the set, and a program gets the set of
 * the program that started it. A call outside the set ends the process before its handler runs.
 */

// Ends the current process unless its set holds the category of syscall nr (exit and pledge have
// none and always pass). nr must be a syscall of this build.
void pledge_check(uint32_t nr);
// Syscalls 13 and 25 (nr): an open for any mode but READ may create or truncate, so it also needs
// wpath and cpath. Ends the current process without them; call before any other work.
void pledge_check_open(uint32_t nr, int mode);

#endif // !ISR80H_PLEDGE_H
