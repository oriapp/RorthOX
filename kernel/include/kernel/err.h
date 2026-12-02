#ifndef _KERNEL_ERR_H
#define _KERNEL_ERR_H

#include <stdint.h>

// A function that returns a pointer can return an error instead: ERR_PTR(-EIO) puts the negative
// status code in the pointer, IS_ERR() tells the two apart and PTR_ERR() takes the code back out.
// Only the top MAX_ERRNO addresses count as errors, so NULL and every real pointer (also one with
// the top bit set) are not errors. ERR_PTR() takes a status code in [-MAX_ERRNO, -1] (or 0, which
// gives NULL), never any other int. Never use IS_ERR() on a word that comes from user space.
#define MAX_ERRNO 4095

#define IS_ERR_VALUE(x) ((uintptr_t)(x) >= (uintptr_t)-MAX_ERRNO)

_Static_assert(IS_ERR_VALUE(-1) && IS_ERR_VALUE(-MAX_ERRNO), "-1 and -4095 must be errors");
_Static_assert(!IS_ERR_VALUE(0) && !IS_ERR_VALUE(0x80000000), "0 and 0x80000000 must not be errors");

static inline void *ERR_PTR(long error)
{
    return (void *)error;
}

// Status codes fit an int, so callers keep them in the int they already use.
static inline int PTR_ERR(const void *ptr)
{
    return (int)(intptr_t)ptr;
}

static inline int IS_ERR(const void *ptr)
{
    return IS_ERR_VALUE(ptr);
}

static inline int IS_ERR_OR_NULL(const void *ptr)
{
    return !ptr || IS_ERR_VALUE(ptr);
}

#endif // !_KERNEL_ERR_H
