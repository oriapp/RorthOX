#ifndef _KERNEL_ASSERT_H
#define _KERNEL_ASSERT_H

#include "sys.h"

// Checks for rules the kernel relies on. They are in every build: each costs one compare and
// branch. A failed check panics with the expression, file and line. Only check what the kernel
// itself must keep true, never something a program can make false.
#define KASSERT(cond)                                                       \
    do                                                                      \
    {                                                                       \
        if (!(cond))                                                        \
        {                                                                   \
            PANIC("assertion failed: " #cond, __FILE__, __LINE__);          \
        }                                                                   \
    } while (0)

#define BUG_ON(cond)                                                        \
    do                                                                      \
    {                                                                       \
        if (cond)                                                           \
        {                                                                   \
            PANIC("BUG: " #cond, __FILE__, __LINE__);                       \
        }                                                                   \
    } while (0)

#define BUG() PANIC("BUG", __FILE__, __LINE__)

#endif // !_KERNEL_ASSERT_H
