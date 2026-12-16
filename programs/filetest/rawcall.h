#ifndef RAWCALL_H
#define RAWCALL_H
#include <stddef.h>
#include <stdint.h>

/*
 * One int 0x80 with every register chosen by the caller (rawcall.asm), for the syscall tests.
 * In: eax (the number) and ebx..ebp are loaded as they are; esp only with RAW_CALL_ESP. Out: each
 * register as the int left it, esp too, and the four data selectors. Returns eax.
 */
struct raw_call
{
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp, esp;
    uint32_t flags;
    uint32_t ds, es, fs, gs;
};

// Load esp from .esp (any value, 0 too) for the int; the real esp comes back afterwards.
#define RAW_CALL_ESP 1
// Load the null selector into ds, es, fs and gs before the int (legal in ring 3).
#define RAW_CALL_NULL_SEGMENTS 2

// rawcall.asm reads and writes these offsets.
_Static_assert(offsetof(struct raw_call, eax) == 0 && offsetof(struct raw_call, ebx) == 4 &&
               offsetof(struct raw_call, ecx) == 8 && offsetof(struct raw_call, edx) == 12 &&
               offsetof(struct raw_call, esi) == 16 && offsetof(struct raw_call, edi) == 20 &&
               offsetof(struct raw_call, ebp) == 24 && offsetof(struct raw_call, esp) == 28 &&
               offsetof(struct raw_call, flags) == 32 && offsetof(struct raw_call, ds) == 36 &&
               offsetof(struct raw_call, es) == 40 && offsetof(struct raw_call, fs) == 44 &&
               offsetof(struct raw_call, gs) == 48 && sizeof(struct raw_call) == 52,
               "struct raw_call layout is shared with rawcall.asm");

int raw_syscall(struct raw_call *call);

#endif
