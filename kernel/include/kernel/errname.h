#ifndef _KERNEL_ERRNAME_H
#define _KERNEL_ERRNAME_H

// Names and messages of the status codes in include/rorthox/errors.tbl, for log lines (Linux's
// errname()). Both take the code negated or not: errname(-ENOENT) and errname(ENOENT) are
// "ENOENT". A code outside the table, 0 included, gives "E?" and "unknown error". The strings
// are constant and never NULL.
const char *errname(int err);
const char *errmsg(int err);

#endif
